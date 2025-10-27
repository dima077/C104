/* $Id: wlfs2formatdev.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

/* This file contains the KernelSpace support for formatting a WLFS2 device.
   We provide a Connection which Virtual AddressSpaces can use to make
   format requests. */

#include <string.h>
#include "wlfs2iodev.h"
#include "wlfs2-logical.h"

char __ghsautoimport_wlfs2_formatdev;

/* To invalidate the device:

        if (dev->wlfs_image)
            wlfs_close(dev->wlfs_image);

        dev->wlfs_image = NULL;

To restart the device:

        dev->wlfs_image = domkflashdev(dev);
*/


/* Start an AsynchronousReceive on the format connection */
void wlfs2_formatdev_init(WlfsDevice *dev)
{
    dev->formatBuffers[0].BufferType  = DataBuffer | LastBuffer;
    dev->formatBuffers[0].TheAddress  = (Address) &dev->formatRequest;
    dev->formatBuffers[0].Length      = sizeof(dev->formatRequest);
    dev->formatBuffers[0].Transferred = 0;

    CheckSuccess(AsynchronousReceive(dev->formatActivity, (Object) dev->formatConnection, dev->formatBuffers));
}

TaskKey *deviceKey = NULL;

/* This function is designed to be called by wlfs_printf().  If a format is
   currently in progress in this task, the message will be passed to the
   formatting client through the format Connection, and the function will
   return true.  If no format is in progress, the function will return false
   and wlfs_printf() should print the string as it normally would. */
Boolean wlfs2_print_format_message(const char *str)
{
    WlfsDevice *dev = NULL;
    int i, len;

    CreateTaskKey(&deviceKey, NULL);

    if (GetTaskKey(deviceKey, &(void *) dev) != Success)
    {
        WlfsAssert(0);

        return false;
    }

    /* If the task key has not yet been set, or if there is no format in
       progress, then wlfs_print() should do a normal print */
    if (!dev || !dev->format_in_progress)
        return false;

    /* Otherwise, a format is in progress.  Send the string in chunks of
       the appropriate size. */
    i   = 0;
    len = strlen(str);

    while (i < len)
    {
        strncpy(dev->formatResponse.str, str + i, FORMAT_RESPONSE_STRLEN);
        dev->formatResponse.str[FORMAT_RESPONSE_STRLEN - 1] = '\0';
        Send(dev->formatConnection, (Address) dev->formatResponse.str, sizeof(dev->formatResponse));
        i += FORMAT_RESPONSE_STRLEN - 1;
    }

    return true;
}

void wlfs2_handle_format_request(WlfsDevice *dev)
{
    Error status;
    Block b, num_blocks;
    WlfsImage *image;

    /* Get the activity status */
    status = GetActivityStatus(dev->formatActivity);

    /* The status should be either Success or WaitingForAReply, anything
       else meant that there was an error in the transfer. */
    /* If the transfer failed, restart it */
    if (status != WaitingForAReply && status != Success)
    {
        wlfs2_formatdev_init(dev);

        return;
    }

    /* If we were sending a response, restart the transfer */
    if (dev->sending_response)
    {
        dev->sending_response = false;
        wlfs2_formatdev_init(dev);

        return;
    }

    /* Switch based on the request that was received */
    switch (dev->formatRequest.cmd)
    {
        case Command_GetFlashInfo:
            /* This command should be using WaitForReply.  If not,
               do nothing. */
            if (status != WaitingForAReply)
                break;

            /* Invalidate the device: */
            image           = dev->wlfs_image;
            dev->wlfs_image = NULL;

            /* Fill in the device info */
            dev->formatResponse.flashinfo.num_blocks = num_blocks = wlfs2_flash_num_blocks(dev->flash_device);
            dev->formatResponse.flashinfo.datasheet_maxbadblocks  = wlfs2_flash_max_bad_blocks(dev->flash_device);

            dev->formatResponse.flashinfo.data_size  = 0;
            dev->formatResponse.flashinfo.spare_size = 0;

            for (b = 0; b < num_blocks; b++)
            {
                dev->formatResponse.flashinfo.data_size += wlfs2_flash_page_size(dev->flash_device, b) * wlfs2_flash_page_count(dev->flash_device, b);
                dev->formatResponse.flashinfo.spare_size += wlfs2_flash_spare_size(dev->flash_device, b) * wlfs2_flash_page_count(dev->flash_device, b);
            }

            /* Try opening the device */
            if (!image)
                image = wlfs_open(dev->flash_device, ~(size_t) 0);

            if (image)
            {
                /* If we succeeded, record that fact. */
                dev->formatResponse.flashinfo.can_wlfs_open = true;

                /* And get the number of spare slots and blocks */
                dev->formatResponse.flashinfo.current_numspareslots  = image->spare_slots;
                dev->formatResponse.flashinfo.current_numspareblocks = image->spare_clusters;
            }
            else
                dev->formatResponse.flashinfo.can_wlfs_open = false;

            dev->bad_blocks = bs_alloc(0, true, num_blocks - 1);

            if (image && !dev->formatRequest.force_new_flash)
            {
                /* And get the number of bad blocks from the opened image */
                dev->formatResponse.flashinfo.current_numbadblocks = bs_count(image->bbm);

                /* Also save a copy of the bad blocks */
                if (dev->bad_blocks)
                {
                    BlockSetIterator iter = BSITERATOR_INIT;
                    Block i;

                    for (i = 0; i < bs_count(image->bbm); i++)
                    {
                        Block badb = bs_iterate(image->bbm, &iter);
                        bs_add(dev->bad_blocks, badb);
                    }
                }
            }
            else
            {
                /* If we failed to open the device, or if the user told us
                   to treat the flash as new, get the number of bad
                   blocks as if it was factory fresh. */
                Block num_bad = 0;

                if (dev->bad_blocks)
                    bs_free(dev->bad_blocks);

                dev->bad_blocks = bs_alloc(0, true, num_blocks - 1);

                for (b = 0; b < num_blocks; b++)
                    if (wlfs2_flash_block_is_bad(dev->flash_device, b))
                    {
                        num_bad++;

                        if (dev->bad_blocks)
                            bs_add(dev->bad_blocks, b);
                    }

                dev->formatResponse.flashinfo.current_numbadblocks = num_bad;
            }

            /* Close the image if it's open: */
            if (image)
            {
                wlfs_close(image);
                image = NULL;
            }

            /* Send back the response */
            dev->formatBuffers[0].BufferType  = DataBuffer | LastBuffer;
            dev->formatBuffers[0].TheAddress  = (Address) &dev->formatResponse;
            dev->formatBuffers[0].Length      = sizeof(dev->formatResponse);
            dev->formatBuffers[0].Transferred = 0;

            CheckSuccess(MoveActivityBuffers(dev->formatActivity, &dev->formatBuffers[0]));
            CheckSuccess(ContinueActivity(dev->formatActivity));
            dev->sending_response = true;
            break;

        case Command_PrintBadBlocks:
        {
            BlockSet bad_blocks   = dev->bad_blocks;
            BlockSetIterator iter = BSITERATOR_INIT;
            Block i;

            /* Set up the task key and pretend that we have a format in
               progress so wlfs_printf() goes back to the user. */
            CreateTaskKey(&deviceKey, NULL);
            SetTaskKey(deviceKey, dev);
            dev->format_in_progress = true;

            for (i = 0; i < bs_count(bad_blocks); i++)
            {
                Block badb = bs_iterate(bad_blocks, &iter);
                wlfs_printf("%llu, ", badb);

                if ((i + 1) % 8 == 0)
                    wlfs_printf("\n");
            }

            wlfs_printf("\n");

            dev->format_in_progress = false;

            /* Send back the final message (empty string) */
            dev->formatResponse.str[0] = 0;
            Send(dev->formatConnection, (Address) &dev->formatResponse, sizeof(dev->formatResponse));
        }

        break;

        case Command_InitBadBlockSet:
        {
            Block max_bad = wlfs2_flash_max_bad_blocks(dev->flash_device);

            if (dev->bad_blocks)
                bs_free(dev->bad_blocks);

            num_blocks      = wlfs2_flash_num_blocks(dev->flash_device);
            dev->bad_blocks = bs_alloc(max_bad, true, num_blocks - 1);
        }

        break;

        case Command_AddToBadBlockSet:
            num_blocks = wlfs2_flash_num_blocks(dev->flash_device);

            if (dev->bad_blocks && dev->formatRequest.bad_block < num_blocks)
                bs_add(dev->bad_blocks, dev->formatRequest.bad_block);

            break;

        case Command_Format:
        {
            BlockSet bad_blocks = dev->bad_blocks;
            int res;

            /* Set up the task key and mark the fact that we have
               a format in progress */
            CreateTaskKey(&deviceKey, NULL);
            SetTaskKey(deviceKey, dev);
            dev->format_in_progress = true;

            if (dev->formatRequest.formatinfo.use_existing_bad_blocks)
                bad_blocks = NULL;

            /* Do the actual format */
            res = wlfs_format(dev->flash_device, dev->formatRequest.formatinfo.spareslots, dev->formatRequest.formatinfo.spareblocks, bad_blocks);

            /* Reclaim the bad block map memory */
            if (dev->bad_blocks)
                bs_free(dev->bad_blocks);

            dev->bad_blocks = NULL;

            if (res == 0)
            {
                /* If the format was successful, try to open the new image */
                dev->wlfs_image = wlfs2_mkflashdev(dev);

                if (!dev->wlfs_image)
                {
                    wlfs_printf("Error: Could not open WLFS image after format\n");
                    res = -1;
                }
            }

            /* Record that the format is done: */
            dev->format_in_progress = false;

            /* Send back the final message (empty string) */
            /* Use the second byte of the string to indicate whether the
               format was successful */
            dev->formatResponse.str[0] = 0;

            if (res == 0)
                dev->formatResponse.str[1] = 1; /* 1 = success */
            else
                dev->formatResponse.str[1] = 0; /* 0 = failure */
            Send(dev->formatConnection, (Address) &dev->formatResponse, sizeof(dev->formatResponse));
        }

        break;

        case Command_Clean:
        {
            BlockSet bad_blocks = dev->bad_blocks;
            Block i;

            /* Set up the task key and mark the fact that we have
               a format in progress */
            CreateTaskKey(&deviceKey, NULL);
            SetTaskKey(deviceKey, dev);
            dev->format_in_progress = true;

            num_blocks = wlfs2_flash_num_blocks(dev->flash_device);

            /* Erase every block of the flash that is not bad */
            for (i = 0; i < num_blocks; i++)
            {
                if (!bs_query(bad_blocks, i))
                {
                    if (wlfs2_flash_eraseblock(dev->flash_device, i) != 0)
                        wlfs_printf("Error: Could not erase block %llu\n", i);
                }
            }

            /* Reclaim the bad block map memory */
            if (dev->bad_blocks)
                bs_free(dev->bad_blocks);

            dev->bad_blocks = NULL;

            /* Record that the format is done: */
            dev->format_in_progress = false;

            /* Send back the final message (empty string) */
            dev->formatResponse.str[0] = 0;
            Send(dev->formatConnection, (Address) &dev->formatResponse, sizeof(dev->formatResponse));
        }

        break;
    }

    /* If we're not sending a response, start waiting for another command */
    if (!dev->sending_response)
        wlfs2_formatdev_init(dev);
}

