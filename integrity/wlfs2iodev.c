/* $Id: wlfs2iodev.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <INTEGRITY.h>
#include <bsp.h>
#include "wlfs.h"
#include "wlfs2-memory.h"
#include "flash_chip.h"
#include "flash_device.h"
#include "nand.h"
#include "format_protocol.h"
#include "wlfs2iodev.h"

#include <string.h>


char __ghsautoimport_wlfs2;

/* Prototype KernelReleaseSemaphore to avoid including kernprot.h.
 * Although this isn't the greatest, if we avoid pulling in a kernel
 * internal header, then the code depends only on BSP source code.
 */
extern Error KernelReleaseSemaphore(Semaphore);

#define WLFS_PRIO 10
#define WLFS_STACK 0x4000

#define REQUEST_ACT_ID 0
#define GC_TIMER_ACT_ID 1
#define FORMAT_ACT_ID 2

static WlfsDevice wlfs2Devices[MAX_NUM_WLFS2_DEVICES];

static void CreateWlfsDevices(void);
void (*__ghsentry_bspuserinit_CreateWlfs2Devices)(void) = CreateWlfsDevices;
static int numWlfsIODeviceVectors                       = 0;

#pragma weak __ghsbegin_flashdevstart
#pragma weak __ghsbegin_flashdevend
#pragma weak __ghsbegin_flashdevchipbase
#pragma weak __ghsend_flashdevchipbase
extern char __ghsbegin_flashdevstart[], __ghsbegin_flashdevend[],
    __ghsbegin_flashdevchipbase[], __ghsend_flashdevchipbase[];

static Error WlfsDevCreateIODevice(IODeviceVector iodev)
{
    return Success;
}

static INLINE Error SignalTask(WlfsDevice *dev)
{
    /* We can't make a real kernel call here (because we're already * executing in the context of a kernel call), so call the kernel
     * internal version.  We also could have call INTERRUPT_ReleaseSemaphore,
     * but there's not much point in doing that since we already know
     * that we're executing in kernel synchronous code.
     */
    if (KernelReleaseSemaphore(dev->ioTaskSignal) != Success)
        return Failure;

    return Success;
}

static Error WlfsDevReadBlock(IODeviceVector iodev, Value BlockType, Value BlockNumber, Address First, Address TheLength)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    if (!dev->wlfs_image)
        return Failure;

    if (dev->requestsPending)
        return TooManyOutstandingRequests;

    if (BlockType != 0)
        return IllegalBlockType;

    if (TheLength != 512)
        return IllegalLength;

    if (BlockNumber >= wlfs_numsectors(dev->wlfs_image))
        return IllegalBlockNumber;

    if (SignalTask(dev) != Success)
        return Failure;

    dev->reads++;
    dev->block_reads++;

    dev->requestsPending = 1;

    dev->task_status    = BEFORE_CRITICAL_SECTION;
    dev->received_reset = false;

    dev->request.type                  = Request_ReadBlock;
    dev->request.readblock.BlockType   = BlockType;
    dev->request.readblock.BlockNumber = BlockNumber;
    dev->request.readblock.First       = First;
    dev->request.readblock.Length      = TheLength;

    return Success;
}

static Error WlfsDevReadBuffers(IODeviceVector iodev, Value BlockType, Value BlockNumber, Buffer *TheBuffers)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    if (dev->requestsPending)
        return TooManyOutstandingRequests;

    if ((TheBuffers[0].BufferType & LastBuffer) == 0)
        return TooManyBuffers;

    if (!dev->wlfs_image)
        return Failure;

    if (TheBuffers[0].Length != 512)
        return IllegalLength;

    if (BlockType != 0)
        return IllegalBlockType;

    if (BlockNumber >= wlfs_numsectors(dev->wlfs_image))
        return IllegalBlockNumber;

    if (SignalTask(dev) != Success)
        return Failure;

    dev->reads++;
    dev->buffer_reads++;

    dev->requestsPending = 1;

    dev->task_status    = BEFORE_CRITICAL_SECTION;
    dev->received_reset = false;

    dev->request.type                    = Request_ReadBuffers;
    dev->request.readbuffers.BlockType   = BlockType;
    dev->request.readbuffers.BlockNumber = BlockNumber;
    dev->request.readbuffers.TheAddress  = TheBuffers[0].TheAddress;
    dev->request.readbuffers.Length      = TheBuffers[0].Length;

    return Success;
}

static Error WlfsDevWriteBlock(IODeviceVector iodev, Value BlockType, Value BlockNumber, Address First, Address TheLength)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    if (!dev->wlfs_image)
        return Failure;

    if (dev->requestsPending)
        return TooManyOutstandingRequests;

    if (BlockType != 0)
        return IllegalBlockType;

    if (TheLength != 512)
        return IllegalLength;

    if (BlockNumber >= wlfs_numsectors(dev->wlfs_image))
        return IllegalBlockNumber;

    if (SignalTask(dev) != Success)
        return Failure;

    dev->writes++;
    dev->block_writes++;

    dev->requestsPending = 1;

    dev->task_status    = BEFORE_CRITICAL_SECTION;
    dev->received_reset = false;

    dev->request.type                   = Request_WriteBlock;
    dev->request.writeblock.BlockType   = BlockType;
    dev->request.writeblock.BlockNumber = BlockNumber;
    dev->request.writeblock.First       = First;
    dev->request.writeblock.Length      = TheLength;

    return Success;
}

static Error WlfsDevWriteBuffers(IODeviceVector iodev, Value BlockType, Value BlockNumber, Buffer *TheBuffers)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    if (dev->requestsPending)
        return TooManyOutstandingRequests;

    if ((TheBuffers[0].BufferType & LastBuffer) == 0)
        return TooManyBuffers;

    if (!dev->wlfs_image)
        return Failure;

    if (TheBuffers[0].Length != 512)
        return IllegalLength;

    if (BlockType != 0)
        return IllegalBlockType;

    if (BlockNumber >= wlfs_numsectors(dev->wlfs_image))
        return IllegalBlockNumber;

    if (SignalTask(dev) != Success)
        return Failure;

    dev->writes++;
    dev->buffer_writes++;

    dev->requestsPending = 1;

    dev->task_status    = BEFORE_CRITICAL_SECTION;
    dev->received_reset = false;

    dev->request.type                     = Request_WriteBuffers;
    dev->request.writebuffers.BlockType   = BlockType;
    dev->request.writebuffers.BlockNumber = BlockNumber;
    dev->request.writebuffers.TheAddress  = TheBuffers[0].TheAddress;
    dev->request.writebuffers.Length      = TheBuffers[0].Length;

    return Success;
}

static Error WlfsDevReadReg(IODeviceVector iodev, Value RegisterNumber, Value *RegisterValue)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    {
        /* Handle this before the switch so it works regardless of whether
         * dev->wlfs_image is set or not */
        if (RegisterNumber == IODEV_BLOCK_READY_REG)
        {
            *RegisterValue            = dev->initialized;
            dev->notify_on_initialize = true;

            return Success;
        }

        /* If we couldn't even initialize the flash chip layer, we'll never
         * be able to work, so return failure. */
        if (!dev->flash_device || !dev->wlfs_image)
            return Failure;

        switch (RegisterNumber)
        {
            case IODEV_BLOCK_SECTSIZE_REG:
                *RegisterValue = 512;
                break;

            case IODEV_BLOCK_NUMSECT_REG:
                *RegisterValue = wlfs_numsectors(dev->wlfs_image);
                break;

            case IODEV_BLOCK_MAXTRANSFER_REG:
                *RegisterValue = 1;
                break;

            case IODEV_BLOCK_NUMCYL_REG:
                *RegisterValue = wlfs_numsectors(dev->wlfs_image) / 256;
                break;

            case IODEV_BLOCK_NUMHEAD_REG:
                *RegisterValue = 1;
                break;

            case IODEV_BLOCK_NUMSECTPERHEAD_REG:
                *RegisterValue = 256;
                break;

            default:
                return IllegalRegisterNumber;
        }
    }

    return Success;
}

static Error WlfsDevWriteReg(IODeviceVector iodev, Value RegisterNumber, Value RegisterValue)
{
    return IllegalRegisterNumber;
}

static INLINE Address min_len(Address a, Address b)
{
    return (a < b) ? a : b;
}

static Error WlfsDevReadStatus(IODeviceVector iodev, Value StatusNumber, void *TheBuffer, Address TheLength)
{
    WlfsDevice *dev = (WlfsDevice *) iodev;

    if (TheLength > sizeof(iodev->LocalBuffer))
        return IllegalLength;

    switch (StatusNumber & 0xFFFF)
    {
        case IODEV_INTR_STATUS:
            TheLength = min_len(TheLength, sizeof(InterruptStatus));

            if (dev->StatusPost - dev->StatusAck > NUM_STATUS)
            {
            }

            if (dev->StatusAck == dev->StatusPost)
            {
                ((InterruptStatus *) TheBuffer)->Cause = NoPendingInterrupt;
                break;
            }

            memcpy(TheBuffer, &dev->StatusArray[dev->StatusAck % NUM_STATUS], TheLength);
            dev->StatusAck++;
            break;


        default:
            return IllegalStatusNumber;
    };

    return Success;
}

static void WlfsDevReset(IODeviceVector iodev)
{
    WlfsDevice *dev     = (WlfsDevice *) iodev;
    IOTaskStatus status = dev->task_status;

    if (dev->task_status == BEFORE_CRITICAL_SECTION)
        dev->received_reset = true;
    else if (dev->task_status == IN_CRITICAL_SECTION)
    {
        dev->received_reset = true;
        dev->task_status    = AFTER_CRITICAL_SECTION;
        KernelReleaseSemaphore(dev->reset_sem);
    }

    /* It's possible that it might be necessary to flush caches on ARM here,
       but it's not clear. */

    /* Note that no new requests will be accepted until the reset status has
       been returned. */
}

static Error IODEVICE_Wlfs2Init(IODeviceVector wlfsVector)
{
    wlfsVector->Create        = WlfsDevCreateIODevice;
    wlfsVector->ReadBlock     = WlfsDevReadBlock;
    wlfsVector->WriteBlock    = WlfsDevWriteBlock;
    wlfsVector->ReadBuffers   = WlfsDevReadBuffers;  /* Implement this? */
    wlfsVector->WriteBuffers  = WlfsDevWriteBuffers; /* Implement this? */
    wlfsVector->ReadRegister  = WlfsDevReadReg;
    wlfsVector->WriteRegister = WlfsDevWriteReg;
    wlfsVector->Reset         = WlfsDevReset;
    wlfsVector->ReadStatus    = WlfsDevReadStatus;
    wlfsVector->WriteStatus   = NULL;

    wlfsVector->IOCoherentNotRequired = true;
#if defined(CACHES_ARE_VIRTUALLY_TAGGED)
    wlfsVector->IOSynchronizationNotRequired = false;
#else
    wlfsVector->IOSynchronizationNotRequired = true;
#endif

    return RegisterIODeviceVector(wlfsVector, wlfsVector->Name);
}

static void CreateWlfsDevices(void)
{
    Value i;

    /* Get the number of instances for WLFS2 */
    numWlfsIODeviceVectors = wlfs2_flash_count_user_instances(FlashUser_WLFS2);

    if (numWlfsIODeviceVectors == 0)
        return;

    if (numWlfsIODeviceVectors > MAX_NUM_WLFS2_DEVICES)
    {
        console_printf("WLFS2: Error: Found a WLFS2 instance number of %d.\n"
                       "              Only instances up to %d are allowed.\n",
                       numWlfsIODeviceVectors - 1, MAX_NUM_WLFS2_DEVICES - 1);
        numWlfsIODeviceVectors = MAX_NUM_WLFS2_DEVICES;
    }

    /* Loop through and initialize IODevices */
    for (i = 0; i < numWlfsIODeviceVectors; i++)
    {
        if (!wlfs2_flash_instance_exists(i))
            continue;

        snprintf(wlfs2Devices[i].iodev_name, MAX_NAME_LENGTH, "WLFSDev%d", i);
        wlfs2Devices[i].iodev.Name = wlfs2Devices[i].iodev_name;
        snprintf(wlfs2Devices[i].ioTask_name, MAX_NAME_LENGTH, "WLFSIOTask%d", i);

        IODEVICE_Wlfs2Init(&wlfs2Devices[i].iodev);
    }
}

static void PostStatus(WlfsDevice *dev, InterruptCause cause, Address id, UINT4 status, Address length)
{
    UINT4 statusPost = dev->StatusPost % NUM_STATUS;


    dev->StatusPost++;
    dev->notify = true;

    dev->StatusArray[statusPost].Cause  = cause;
    dev->StatusArray[statusPost].Id     = id;
    dev->StatusArray[statusPost].Status = status;
    dev->StatusArray[statusPost].Length = length;
}

static int wlfs2_enter_critsec(void *cookie)
{
    WlfsDevice *dev = cookie;

    WlfsAssert(dev->task_status == BEFORE_CRITICAL_SECTION);

    dev->task_status = IN_CRITICAL_SECTION;

    if (dev->received_reset)
    {
        dev->task_status = AFTER_CRITICAL_SECTION;

        return -1;
    }

    return 0;
}

static void wlfs2_exit_critsec(void *cookie)
{
    WlfsDevice *dev = cookie;

    WlfsAssert(dev->task_status == IN_CRITICAL_SECTION);
    WlfsAssert(!dev->received_reset);

    dev->task_status = AFTER_CRITICAL_SECTION;
}

static Object ResetHandler(Value Identification, Value *DoSend, Buffer **Buffers)
{
    WlfsDevice *dev = ((ResetInfo *) Identification)->dev;

    /* WlfsDevReset() sets the task status to AFTER_CRITICAL_SECTION */
    WlfsAssert(dev->task_status == AFTER_CRITICAL_SECTION);

    wlfs_break_critsec(dev->wlfs_image);

    /* wlfs_break_critsec() should not return */
    WlfsAssert(0);

    return NULLObject;
}

static INLINE void MakeCoherent(Address addr, Length len)
{
#if defined(CACHES_ARE_VIRTUALLY_TAGGED)
    ASP_FlushCaches(addr, len);
#endif
}

WlfsImage *wlfs2_mkflashdev(WlfsDevice *dev)
{
    extern size_t __ghs_wlfs_gc_window;
#pragma weak __ghs_wlfs_gc_window

    WlfsImage *ret;
    size_t gc_window = 100;

    if (&__ghs_wlfs_gc_window != NULL)
        gc_window = __ghs_wlfs_gc_window;

    ret = wlfs_open(dev->flash_device, gc_window);

    if (ret)
    {
        /* Set up the device for reset handling */
        wlfs_set_cookie(ret, dev);
        wlfs_set_critsec_functions(ret, wlfs2_enter_critsec, wlfs2_exit_critsec);
    }

    return ret;
}

static void WlfsDevTaskEntry(void)
{
    Address taskid;
    WlfsDevice *dev;
    Error E;
    int i;

    if ((E = GetTaskIdentification(CurrentTask(), &taskid)) != Success)
    {
        console_printf("WLFS2: Error %d setting up IO task. Exiting.\n", E);
        Exit(1);
    }

    dev               = (WlfsDevice *) taskid;
    dev->flash_device = wlfs2_flash_open(dev->device_num);

    if (!dev->flash_device)
    {
        console_printf("WLFS2: Error: Could not initialize instance %d\n", dev->device_num);

        if (dev->notify_on_initialize)
        {
            PostStatus(dev, ReadRegisterCompleted, IODEV_BLOCK_READY_REG, 0, 0);
            INTERRUPT_IODeviceNotifyTask(&dev->iodev);
            dev->notify = false;
        }

        Exit(1);
    }

    dev->surface_blocks = 0;

    for (i = 0; i < wlfs2_flash_num_blocks(dev->flash_device); i++)
        dev->surface_blocks += wlfs2_flash_page_count(dev->flash_device, i) * wlfs2_flash_page_size(dev->flash_device, i) / 512;

    dev->wlfs_image = wlfs2_mkflashdev(dev);

    if (!dev->wlfs_image)
        console_printf("WLFS2: Error: Could not find WLFS image in instance %d\n", dev->device_num);

    db_printf("WLFS IO task started.\n");

    /* If IODEV_BLOCK_READY_REG was read while we were still initializing,
     * notify the client that we're ready now (even if we don't have a valid * logical device below us) */
    dev->initialized = true;

    if (dev->notify_on_initialize)
    {
        PostStatus(dev, ReadRegisterCompleted, IODEV_BLOCK_READY_REG, 0, 0);
        INTERRUPT_IODeviceNotifyTask(&dev->iodev);
        dev->notify = false;
    }

    /* Get activities receiving as appropriate. */
    CheckSuccess(AsynchronousReceive(dev->requestActivity, (Object) dev->ioTaskSignal, NULL));
    CheckSuccess(AsynchronousReceive(dev->reset_act, (Object) dev->reset_sem, NULL));
    CheckSuccess(AsynchronousReceive(dev->gc_timer_act, (Object) dev->gc_timer_clock, NULL));

#ifdef ENABLE_FORMAT
    if (dev->formatConnection)
        wlfs2_formatdev_init(dev);

#endif

    while (1)
    {
        Value act_id;

        WaitForActivity(&act_id);

        if (act_id == GC_TIMER_ACT_ID)
        {
            /* Re-receive, then do the speculative garbage collection */
            CheckSuccess(AsynchronousReceive(dev->gc_timer_act, (Object) dev->gc_timer_clock, NULL));

            /* Currently, there is no speculative garbage collection. */
            continue;
#ifdef ENABLE_FORMAT
        }
        else if (act_id == FORMAT_ACT_ID)
        {
            /* If a format request, send on to the formatting layer */
            wlfs2_handle_format_request(dev);

            continue;
#endif
        }
        else if (act_id == REQUEST_ACT_ID)
            CheckSuccess(AsynchronousReceive(dev->requestActivity, (Object) dev->ioTaskSignal, NULL));

        WlfsAssert(act_id == REQUEST_ACT_ID);

        if (!dev->wlfs_image)
        {
            /* If we are in the middle of formatting, ignore this request */
            dev->requestsPending = 0;
            continue;
        }

        WlfsAssert(dev->requestsPending == 1);

        switch (dev->request.type)
        {
            case Request_ReadBlock:
            {
                void *buf = (void *) dev->request.readblock.First;
                ssize_t ret;
                UINT4 error_status = INT_STATUS_DEV_ERROR;

                WlfsAssert(dev->task_status == BEFORE_CRITICAL_SECTION);

                ret = wlfs_readblock(dev->wlfs_image, buf, dev->request.readblock.BlockNumber);

                WlfsAssert(dev->task_status != IN_CRITICAL_SECTION);

                if (dev->task_status == AFTER_CRITICAL_SECTION && dev->received_reset)
                {
                    /* If the device was reset before or during the critical
                       section, return the appropriate status */
                    error_status = INT_STATUS_DEV_RESET;
                    ret          = -1;

                    /* And start listening for more resets.  If we were reset
                       before the critical section, this should fail with
                       WaitingForSend. */
                    E = AsynchronousReceive(dev->reset_act, (Object) dev->reset_sem, NULL);
                    WlfsAssert(E == Success || E == WaitingForSend);
                }
                else
                {
                    /* If there was no reset, ensure cache coherency */
                    MakeCoherent(dev->request.readblock.First, 512);
                }


                if (ret < (ssize_t) dev->request.readblock.Length)
                    PostStatus(dev, ReadBlockAbortedDueToDeviceError, dev->request.readblock.BlockNumber, error_status, dev->request.readblock.Length);
                else
                    PostStatus(dev, ReadBlockCompleted, dev->request.readblock.BlockNumber, 0, dev->request.readblock.Length);
            }

            break;


            case Request_ReadBuffers:
            {
                void *buf = (void *) dev->request.readbuffers.TheAddress;
                ssize_t ret;
                UINT4 error_status = INT_STATUS_DEV_ERROR;


                WlfsAssert(dev->task_status == BEFORE_CRITICAL_SECTION);

                ret = wlfs_readblock(dev->wlfs_image, buf, dev->request.readbuffers.BlockNumber);

                WlfsAssert(dev->task_status != IN_CRITICAL_SECTION);

                if (dev->task_status == AFTER_CRITICAL_SECTION && dev->received_reset)
                {
                    /* If the device was reset before or during the critical
                       section, return the appropriate status */
                    error_status = INT_STATUS_DEV_RESET;
                    ret          = -1;

                    /* And start listening for more resets.  If we were reset
                       before the critical section, this should fail with
                       WaitingForSend. */
                    E = AsynchronousReceive(dev->reset_act, (Object) dev->reset_sem, NULL);
                    WlfsAssert(E == Success || E == WaitingForSend);
                }
                else
                {
                    /* If there was no reset, ensure cache coherency */
                    MakeCoherent(dev->request.readblock.First, 512);
                }

                if (ret < (ssize_t) dev->request.readbuffers.Length)
                    PostStatus(dev, ReadBlockAbortedDueToDeviceError, dev->request.readbuffers.BlockNumber, error_status, dev->request.readbuffers.Length);
                else
                    PostStatus(dev, ReadBlockCompleted, dev->request.readbuffers.BlockNumber, 0, dev->request.readbuffers.Length);
            }

            break;


            case Request_WriteBlock:
            {
                void *buf = (void *) dev->request.writeblock.First;
                ssize_t ret;
                UINT4 error_status = INT_STATUS_DEV_ERROR;

                /* Ensure cache coherency */
                MakeCoherent(dev->request.writeblock.First, 512);

                WlfsAssert(dev->task_status == BEFORE_CRITICAL_SECTION);

                ret = wlfs_writeblock(dev->wlfs_image, buf, dev->request.writeblock.BlockNumber);

                WlfsAssert(dev->task_status != IN_CRITICAL_SECTION);

                if (dev->task_status == AFTER_CRITICAL_SECTION && dev->received_reset)
                {
                    /* If the device was reset before or during the critical
                       section, return the appropriate status */
                    error_status = INT_STATUS_DEV_RESET;
                    ret          = -1;

                    /* And start listening for more resets.  If we were reset
                       before the critical section, this should fail with
                       WaitingForSend. */
                    E = AsynchronousReceive(dev->reset_act, (Object) dev->reset_sem, NULL);
                    WlfsAssert(E == Success || E == WaitingForSend);
                }
                else
                {
                    /* If there was no reset, ensure cache coherency */
                    MakeCoherent(dev->request.readblock.First, 512);
                }

                if (ret < (ssize_t) dev->request.writeblock.Length)
                    PostStatus(dev, WriteBlockAbortedDueToDeviceError, dev->request.writeblock.BlockNumber, error_status, dev->request.writeblock.Length);
                else
                    PostStatus(dev, WriteBlockCompleted, dev->request.writeblock.BlockNumber, 0, dev->request.writeblock.Length);
            }

            break;


            case Request_WriteBuffers:
            {
                void *buf = (void *) dev->request.writebuffers.TheAddress;
                ssize_t ret;
                UINT4 error_status = INT_STATUS_DEV_ERROR;

                /* Ensure cache coherency */
                MakeCoherent(dev->request.writebuffers.TheAddress, 512);

                WlfsAssert(dev->task_status == BEFORE_CRITICAL_SECTION);

                ret = wlfs_writeblock(dev->wlfs_image, buf, dev->request.writebuffers.BlockNumber);

                WlfsAssert(dev->task_status != IN_CRITICAL_SECTION);

                if (dev->task_status == AFTER_CRITICAL_SECTION && dev->received_reset)
                {
                    /* If the device was reset before or during the critical
                       section, return the appropriate status */
                    error_status = INT_STATUS_DEV_RESET;
                    ret          = -1;

                    /* And start listening for more resets.  If we were reset
                       before the critical section, this should fail with
                       WaitingForSend. */
                    E = AsynchronousReceive(dev->reset_act, (Object) dev->reset_sem, NULL);

                    WlfsAssert(E == Success || E == WaitingForSend);
                }
                else
                {
                    /* If there was no reset, ensure cache coherency */
                    MakeCoherent(dev->request.readblock.First, 512);
                }

                if (ret < (ssize_t) dev->request.writebuffers.Length)
                    PostStatus(dev, WriteBlockAbortedDueToDeviceError, dev->request.writebuffers.BlockNumber, error_status, dev->request.writebuffers.Length);
                else
                    PostStatus(dev, WriteBlockCompleted, dev->request.writebuffers.BlockNumber, 0, dev->request.writebuffers.Length);
            }

            break;
        }

        dev->requestsPending = 0;

        /* Notify the IODevice that the operation is complete */
        if (dev->notify)
        {
            INTERRUPT_IODeviceNotifyTask(&dev->iodev);
            dev->notify = false;
        }
    }
}

static void WlfsIOTaskCleanup(WlfsDevice *dev)
{
    if (dev->ioTaskSignal)
        CloseSemaphore(dev->ioTaskSignal);

    if (dev->reset_sem)
        CloseSemaphore(dev->reset_sem);

    if (dev->reset_act)
        CloseActivity(dev->reset_act);

#ifdef ENABLE_FORMAT
    if (dev->formatActivity)
        CloseActivity(dev->formatActivity);

    if (dev->formatConnection)
        CloseConnection(dev->formatConnection);

#endif
    if (dev->ioTask)
        CloseANSICTask(dev->ioTask);

    if (dev->requestActivity)
        CloseActivity(dev->requestActivity);

    if (dev->gc_timer_clock)
        CloseClock(dev->gc_timer_clock);

    if (dev->gc_timer_act)
        CloseActivity(dev->gc_timer_act);
}

static void WlfsIOTaskInit(WlfsDevice *dev, int device_num)
{
    Time timeslice = { 0, 1 };

    /* Save the device number (selects which flash device to use) */
    dev->device_num = device_num;

    /* Create a Semaphore with which to wake up the IO task */
    if (CreateSemaphore(0, &dev->ioTaskSignal) != Success)
    {
        console_printf("WLFS2: Unable to create task signal.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    /* Create a Semaphore for IODevice resets */
    if (CreateSemaphore(0, &dev->reset_sem) != Success)
    {
        console_printf("WLFS2: Unable to create reset signal.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

#ifdef ENABLE_FORMAT
    /* Create a Connection for format requests, if necessary */
    {
        Connection remoteFormatConnection;
        char buf[MAX_NAME_LENGTH];

        if (CreateConnection(&remoteFormatConnection, &dev->formatConnection) != Success)
        {
            console_printf("WLFS2: Unable to create format connection."
                           "  Formatting is disabled.\n");
            dev->formatConnection = NULLConnection;
        }
        else
        {
            /* Now give the remote connection to the ResourceManager */
            snprintf(buf, MAX_NAME_LENGTH, "WLFSFormat%d", dev->device_num);

            if (RegisterLinkableResource((Object) remoteFormatConnection, buf, "!systempassword") != Success)
            {
                console_printf("WLFS2: Unable to register format connection."
                               "  Formatting is disabled.\n");
                CloseConnection(dev->formatConnection);
                dev->formatConnection = NULLConnection;
            }
        }

        dev->bad_blocks       = NULL;
        dev->sending_response = false;
    }

#endif

    /* There are no requests pending initially */
    dev->requestsPending      = 0;
    dev->notify               = false;
    dev->initialized          = false;
    dev->notify_on_initialize = false;

    dev->task_status = AFTER_CRITICAL_SECTION;

    if (CreateANSICTask((Address) WLFS_PRIO, (Address) WlfsDevTaskEntry, (Address) WLFS_STACK, dev->ioTask_name, &dev->ioTask) != Success)
    {
        console_printf("WLFS2: Unable to create IO task.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    if (SetTaskTimer(dev->ioTask, TIMESLICEINDEX, &timeslice) != Success)
    {
        console_printf("WLFS2: Unable to change timeslice of IO task.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    if (SetTaskIdentification(dev->ioTask, (Value) dev) != Success)
    {
        console_printf("WLFS2: Unable to initialize IO task.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    dev->reset_info.reserved = 0;
    dev->reset_info.handler  = ResetHandler;
    dev->reset_info.dev      = dev;

    /* Create an interrupt Activity for IODevice resets */
    if (CreateActivity(dev->ioTask, 200, true, (Value) &dev->reset_info, &dev->reset_act) != Success)
    {
        console_printf("WLFS2: Unable to create reset activity.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    /* Create an activity for IODevice I/O requests */
    if (CreateActivity(dev->ioTask, 126, false, REQUEST_ACT_ID, &dev->requestActivity) != Success)
    {
        console_printf("WLFS2: Unable to create request activity.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

#ifdef ENABLE_FORMAT
    /* Create an activity for format requests, if necessary */
    if (dev->formatConnection != NULLConnection)
    {
        if (CreateActivity(dev->ioTask, 126, false, FORMAT_ACT_ID, &dev->formatActivity) != Success)
        {
            console_printf("WLFS2: Unable to create format activity.\n");
            WlfsIOTaskCleanup(dev);

            return;
        }
    }

#endif

    /* Create the background GC clock and its associated activity */
    if (CreateVirtualClock(HighestResStandardClock, CLOCK_ALARM, &dev->gc_timer_clock) != Success)
    {
        console_printf("WLFS2: Unable to create GC clock.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    if (CreateActivity(dev->ioTask, 10, false, GC_TIMER_ACT_ID, &dev->gc_timer_act) != Success)
    {
        console_printf("WLFS2: Unable to create GC clock activity.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    if (RunTask(dev->ioTask) != Success)
    {
        console_printf("WLFS2: Unable to run IO task.\n");
        WlfsIOTaskCleanup(dev);

        return;
    }

    /* success */
    return;
}

#include "boot.h"

static Error WlfsInit(void)
{
    extern size_t __ghs_wlfs2_heap_limit;
#pragma weak __ghs_wlfs2_heap_limit

    fdbool ret;

    /* Initialize the board-level nand functions */
    nand_initialize_board_interfaces();

    /* Set the heap limit */
    if (&__ghs_wlfs2_heap_limit == NULL)
    {
        /* If the symbol does not exist, there is no heap limit: */
        ret = wlfs_memory_init(false, 0);
    }
    else
        ret = wlfs_memory_init(true, __ghs_wlfs2_heap_limit);

    if (!ret)
    {
        console_printf("WLFS2: Error: Could not set heap limit\n");

        return Failure;
    }

    if (numWlfsIODeviceVectors != 0)
    {
        int i;

        for (i = 0; i < numWlfsIODeviceVectors; i++)
            if (wlfs2_flash_instance_exists(i))
                WlfsIOTaskInit(&wlfs2Devices[i], i);

        return Success;
    }
    else
        return Failure;
}

static char *wlfs_depends[]             = { "Resource Manager", NULL };
BootModule __ghsentry_boot_module_wlfs2 = { WlfsInit,
                                            NULL,
                                            "WLFS2",
                                            wlfs_depends };

