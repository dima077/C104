/* $Id: wlfs2_format.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <stdlib.h>
#include <stdio.h>
#include <util/getopt.h>
#include <stdarg.h>
#include <setjmp.h>
#include <INTEGRITY.h>
#include <string.h>
#include <ctype.h>
#include "format_protocol.h"
#include "wlfs.h"
#include <sys/bsd_vfslib.h>
#include <sys/dkio.h>
#include <sys/disklabel.h>
#include <fcntl.h>
#include <INTEGRITY_version.h>

static INLINE int do_device_open(const char *path, int flags)
{
#if (__INTEGRITY_MAJOR_VERSION == 5) && (__INTEGRITY_MINOR_VERSION == 0) && \
    (__INTEGRITY_PATCH_VERSION <= 3)

    /* For INTEGRITY 5.0.3 and below this had 3 arguments */
    return __bsd_device_open(path, flags, 0);
#else
    return __bsd_device_open(path, flags);
#endif
}

#define MAX_STRING_LEN 64

extern char *__progname;

IODevice iod                = NULLIODevice;
Connection formatConnection = NULLConnection;

static void usage(void)
{
    /* ||  ||  ||  || */
    fprintf(stderr, "usage: %s [-h] [-n] [-a] [-p] [-c] [-s spareslots] [-b spareblocks]\n"
                    "       [-B block1,block2,...,blockN] [IODeviceName]\n\n"
                    "The easiest way to use %s is in interactive mode, with no arguments\n"
                    "on the command line.  For automatic mode, the following options might\n"
                    "be useful:\n\n"
                    "  -a               Run automatically.  (Requires an IODeviceName parameter)\n"
                    "                   If not specified, interactive mode will be used.\n"
                    "  -b spareblocks   Specifies the maximum number of bad blocks that WLFS\n"
                    "                   will be able to tolerate\n"
                    "  -B block1,...    Specifies the list of bad blocks on this device.  The block\n"
                    "                   numbers should be separated by commas with no spaces\n"
                    "                   between them.  To specify an empty bad block list,\n"
                    "                   pass \"-B -\".  This option is necessary when formatting\n"
                    "                   a flash device that is not in a factory-new state and\n"
                    "                   that is not currently formatted with WLFS.\n"
                    "  -c               Clean the flash instead of erasing it.  Erases all the good\n"
                    "                   flash blocks so that the flash is close to a factory-clean\n"
                    "                   state.\n"
                    "  -h               Display this help and exit.\n"
                    "  -n               Force this flash device to be treated as if it was in a\n"
                    "                   factory-clean state.  (This option should only be used in\n"
                    "                   exceptional circumstances.)\n"
                    "  -p               Automatically prepare an FFS filesystem image with a proper\n"
                    "                   disklabel.\n"
                    "  -s spareslots    Specifies the number of spare 512-byte slots that WLFS\n"
                    "                   will leave empty to improve performance.\n"
                    "  -v               Verbose mode: print out the bad block list.\n",
            __progname, __progname);
    exit(1);
}

static INLINE void errx(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);

    if (iod)
        CloseIODevice(iod);

    if (formatConnection)
        CloseConnection(formatConnection);

    exit(1);
}

int wlfs2_format_main(int argc, char *argv[])
{
    LBN spareslots          = ~(LBN) 0;
    Boolean spareslots_set  = false;
    Block spareblocks       = ~(Block) 0;
    Boolean spareblocks_set = false;
    char *badblocks         = NULL;
    Block numbadblocks      = 0;
    static char badblockstr[1024];
    Boolean force_new_flash = false;
    Boolean automatic       = false;
    Boolean prepare_fs      = false;
    Boolean verbose         = false;
    Boolean clean_mode      = false;
    char iodevicename[MAX_STRING_LEN], formatname[MAX_STRING_LEN];
    int iodevicenum;
    char *opstring;
    int ch;
    Wlfs2FormatRequest request;
    Wlfs2FormatResponse inforesponse;
    Buffer buf[2];

    getopt_init(argv[0]);

    opstring = "s:b:B:nahpvc";

    while ((ch = getopt(argc, argv, opstring)) != -1)
    {
        switch (ch)
        {
            case 's':
            {
                LBN maybespareslots;
                char *endptr;

                maybespareslots = strtoull(optarg, &endptr, 10);

                if ((*optarg != '\0') && (*endptr == '\0'))
                {
                    spareslots     = maybespareslots;
                    spareslots_set = true;
                }
                else
                    errx("%s: bad spare slots value\n", optarg);
            }

            break;

            case 'b':
            {
                LBN maybespareblocks;
                char *endptr;

                maybespareblocks = strtoull(optarg, &endptr, 10);

                if ((*optarg != '\0') && (*endptr == '\0'))
                {
                    spareblocks     = maybespareblocks;
                    spareblocks_set = true;
                }
                else
                    errx("%s: bad spare blocks value\n", optarg);
            }

            break;

            case 'B':
            {
                int i = 0;

                badblocks = optarg;

                /* Check that the bad block string is either "-" or a list
                   of digits and commas */
                if (0 != strcmp(badblocks, "-"))
                {
                    while (badblocks[i] != '\0')
                    {
                        if (!isdigit(badblocks[i]) && badblocks[i] != ',')
                            errx("%s: error in bad block list\n", optarg);

                        i++;
                    }
                }
            }

            break;

            case 'n':          
                force_new_flash = true;

            break;

            case 'a':
                automatic = true;
            break;

            case 'p':
                prepare_fs = true;
            break;

            case 'v':
                verbose = true;
            break;

            case 'c':
                clean_mode = true;
            break;

            case 'h':
            default:
                usage();
        }
    }

    argc -= optind;
    argv += optind;

    if (argc > 1 || (argc == 0 && automatic))
        usage();

    if (argc == 0)
    {
        int len;

        /* If there is no device name on the command line, ask the user: */
        printf("Enter the name of the WLFS IODevice to format (example: WLFSDev0): ");
        fflush(stdout);

        if (fgets(iodevicename, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        /* Remove the trailing newline: */
        len = strlen(iodevicename);

        if (len > 0)
            iodevicename[len - 1] = '\0';
    }
    else
    {
        /* Otherwise take the one that was on the command line: */
        strncpy(iodevicename, argv[0], MAX_STRING_LEN);
        iodevicename[MAX_STRING_LEN - 1] = '\0';
    }

    /* Check the IODevice name: */
    if (0 != strncmp(iodevicename, "WLFSDev", 7))
    {
        /* If the name does not begin with 'WLFSDev', it is invalid */
        errx("%s: Invalid WLFS IODevice name\n", iodevicename);
    }

    {
        char *endptr;

        iodevicenum = strtol(iodevicename + 7, &endptr, 10);

        if (iodevicename[7] == '\0' || *endptr != '\0')
            errx("%s: Invalid WLFS IODevice name\n", iodevicename);
    }

    /* Retrieve the iodevice: */
    if (RequestResource((Object *) &iod, iodevicename, "!systempassword") != Success)
        errx("%s: Could not find an IODevice with this name\n", iodevicename);

    /* Retrieve the flash connection for this device: */
    snprintf(formatname, MAX_STRING_LEN, "WLFSFormat%d", iodevicenum);

    if (RequestResource((Object *) &formatConnection, formatname, "!systempassword") != Success)
        errx("%s: Could not open this device for formatting\n"
             "  (Are you sure that you're using libwlfs2iodev, not "
             "libwlfs2iodev-noformat?)\n",
             iodevicename);

    /* Retrieve the flash information */
    buf[0].BufferType  = DataBuffer | WaitForReply;
    buf[0].TheAddress  = (Address) &request;
    buf[0].Length      = sizeof(request);
    buf[0].Transferred = 0;

    buf[1].BufferType  = DataBuffer | LastBuffer;
    buf[1].TheAddress  = (Address) &inforesponse;
    buf[1].Length      = sizeof(inforesponse);
    buf[1].Transferred = 0;

    request.cmd             = Command_GetFlashInfo;
    request.force_new_flash = force_new_flash;

    printf("Requesting current information about the flash...\n");
    fflush(stdout);

    if (SynchronousSend(formatConnection, buf) != Success)
        errx("Error making format request\n");

    if (inforesponse.flashinfo.can_wlfs_open)
        printf("\nFlash Info:\n"
               "  Flash is currently formatted with WLFS\n");
    else
        printf("\nFlash Info:\n"
               "  Flash is not formatted with WLFS\n");

    printf("  Number of blocks:     %20llu\n"
           "  Data size in bytes:   %20llu (%.2f MB)\n"
           "  Spare size in bytes:  %20llu (%.2f MB)\n",
           inforesponse.flashinfo.num_blocks, inforesponse.flashinfo.data_size, (double) inforesponse.flashinfo.data_size / 1048576, inforesponse.flashinfo.spare_size, (double) inforesponse.flashinfo.spare_size / 1048576);

    if (~inforesponse.flashinfo.datasheet_maxbadblocks == 0)
        printf("  Maximum number of bad blocks:    unknown\n");
    else
        printf("  Maximum number of bad blocks:%13llu (according to flash data sheets)\n", inforesponse.flashinfo.datasheet_maxbadblocks);

    if (inforesponse.flashinfo.can_wlfs_open && !force_new_flash)
        printf("  Bad blocks in the WLFS image:%13llu\n"
               "  Spare blocks in the WLFS image:%11llu\n"
               "  Spare slots in the WLFS image:%12llu\n\n",
               inforesponse.flashinfo.current_numbadblocks, inforesponse.flashinfo.current_numspareblocks, inforesponse.flashinfo.current_numspareslots);
    else
        printf("  Bad blocks in flash:  %20llu\n"
               "    (only valid if the flash is in a factory-clean state)\n\n",
               inforesponse.flashinfo.current_numbadblocks);

    fflush(stdout);

    if (verbose)
    {
        /* Print out the list of bad blocks */
        printf("List of bad blocks:\n");
        request.cmd             = Command_PrintBadBlocks;
        request.force_new_flash = force_new_flash;

        if (Send(formatConnection, (Address) &request, sizeof(request)) != Success)
            errx("Communications failure while sending bad block list request\n");

        /* Wait for string responses and spit them out */
        while (1)
        {
            Address actuallen;
            Wlfs2FormatResponse r;

            if (Receive(formatConnection, (Address) &r, sizeof(r), &actuallen) != Success)
                errx("Communications failure during format\n");

            if (r.str[0] == '\0')
                break;

            printf("%s", r.str);
        }
    }

    fflush(stdout);

    /* Set up some defaults if necessary: */
    if (~spareblocks == 0)
        spareblocks = inforesponse.flashinfo.datasheet_maxbadblocks;

    if (~spareslots == 0)
    {
        /* The default number of spare slots is 1/16 of the number of
           useable slots.  Each slot is 512 data bytes, but the first
           slot in each block is reserved for a header.  This calculation
           is slightly wrong if WLFS starts grouping multiple blocks into
           a single cluster, but it's a good estimate anyway... */
        spareslots = (inforesponse.flashinfo.data_size / 512 - inforesponse.flashinfo.num_blocks) / 16;
    }


    /* Abort if in clean mode and can't find a WLFS image */
    if (clean_mode && !inforesponse.flashinfo.can_wlfs_open)
        errx("\nError: Can't clean flash: no WLFS image found.\n");

    /* Ask for the remaining parameters: */

    /* Number of spare blocks */
    if (!automatic && !spareblocks_set && !clean_mode)
    {
        int len;
        char str[MAX_STRING_LEN];
        char *endptr;

        printf("\nEnter the number of spare blocks, which is the total number of bad blocks that\n"
               "WLFS will be able to tolerate [%llu]: ",
               spareblocks);
        fflush(stdout);

        if (fgets(str, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        /* Remove the trailing newline: */
        len = strlen(str);

        if (len > 0)
            str[len - 1] = '\0';

        if (str[0] != '\0')
        {
            /* If the user specified something, convert it: */
            spareblocks = strtoull(str, &endptr, 10);
        }
    }

    /* Number of spare slots */
    if (!automatic && !spareslots_set && !clean_mode)
    {
        int len;
        char str[MAX_STRING_LEN];
        char *endptr;

        printf("\nEnter the number of spare slots which will be left empty by WLFS to provide\n"
               "better performance (the default is fine in most cases) [%llu]: ",
               spareslots);
        fflush(stdout);

        if (fgets(str, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        /* Remove the trailing newline: */
        len = strlen(str);

        if (len > 0)
            str[len - 1] = '\0';

        if (str[0] != '\0')
        {
            /* If the user specified something, convert it: */
            spareslots = strtoull(str, &endptr, 10);
        }
    }

    /* Bad block map */
    if (!automatic && badblocks == NULL)
    {
        char str[MAX_STRING_LEN];

        if (inforesponse.flashinfo.can_wlfs_open && !force_new_flash)
            printf("\nDo you wish to provide a list of the bad blocks on the device?  If not, the\n"
                   "bad block list from the existing WLFS image will be used.  (yes/no) [no]: ");
        else
            printf("\nDo you wish to provide a list of the bad blocks on the device?  If not, the\n"
                   "formatter will assume that the flash is in a factory-clean state when\n"
                   "determining the bad blocks.  (yes/no) [no]: ");

        fflush(stdout);

        if (fgets(str, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        /* If yes, get the bad block list */
        if (tolower(str[0]) == 'y')
        {
            int i = 0, len;

            printf("\nEnter the list of bad block numbers, separated by spaces or commas:\n> ");
            fflush(stdout);

            if (fgets(badblockstr, sizeof(badblockstr), stdin) == NULL)
                errx("\nError while reading\n");

            badblocks = badblockstr;

            /* Remove the trailing newline: */
            len = strlen(badblocks);

            if (len > 0)
                badblocks[len - 1] = '\0';

            /* Check that the list has only digits, commas, and spaces: */
            while (badblocks[i] != '\0')
            {
                if (!isdigit(badblocks[i]) && badblocks[i] != ',' && badblocks[i] != ' ')
                    errx("Illegal character in bad block list (%c)\n", badblocks[i]);

                i++;
            }
        }
    }

    /* Send the bad block map, if specified */
    if (badblocks)
    {
        int i           = 0;
        Block block_num = 0;

        numbadblocks = 0;

        request.cmd = Command_InitBadBlockSet;

        if (Send(formatConnection, (Address) &request, sizeof(request)) != Success)
            errx("Communications failure while initializing bad block set\n");

        while (1)
        {
            if (isdigit(badblocks[i]))
            {
                block_num *= 10;
                block_num += badblocks[i] - '0';
            }
            else
            {
                if (i > 0 && isdigit(badblocks[i - 1]))
                {
                    request.cmd       = Command_AddToBadBlockSet;
                    request.bad_block = block_num;

                    if (block_num >= inforesponse.flashinfo.num_blocks)
                        errx("Illegal block number %llu in bad block list\n", block_num);

                    if (Send(formatConnection, (Address) &request, sizeof(request)) != Success)
                        errx("Communications failure while sending bad block "
                             "set\n");

                    numbadblocks++;
                    block_num = 0;
                }

                if (badblocks[i] == '\0')
                    break;
            }

            i++;
        }
    }

    if (!clean_mode)
    {
        /* Print out the format information: */
        printf("\nStarting to format with the following parameters:\n"
               "  Spare blocks: %llu\n"
               "  Spare slots:  %llu\n",
               spareblocks, spareslots);
    }
    else
        printf("\nStarting to clean the flash:\n");

    if (badblocks)
        printf("  Using a user-supplied bad block list (%llu blocks)\n", numbadblocks);
    else if (!inforesponse.flashinfo.can_wlfs_open || force_new_flash)
        printf("  Using the bad block information from a clean flash chip (%llu blocks)\n", inforesponse.flashinfo.current_numbadblocks);
    else
        printf("  Using the bad block list from the old WLFS image (%llu blocks)\n", inforesponse.flashinfo.current_numbadblocks);

    if (!automatic)
    {
        char str[MAX_STRING_LEN];

        if (!clean_mode)
            printf("\nAre you sure that you want to format %s? (yes/no) [no]: ", iodevicename);
        else
            printf("\nAre you sure that you want to clean %s? (yes/no) [no]: ", iodevicename);

        fflush(stdout);

        if (fgets(str, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        if (tolower(str[0]) != 'y')
            errx("Aborting format.\n");
    }

    /* Send the format command */
    if (!clean_mode)
    {
        request.cmd                    = Command_Format;
        request.formatinfo.spareslots  = spareslots;
        request.formatinfo.spareblocks = spareblocks;
    }
    else
        request.cmd = Command_Clean;

    if (badblocks || force_new_flash)
        request.formatinfo.use_existing_bad_blocks = false;
    else
        request.formatinfo.use_existing_bad_blocks = true;

    if (Send(formatConnection, (Address) &request, sizeof(request)) != Success)
        errx("Communications failure while sending format command\n");

    /* Wait for string responses and spit them out */
    while (1)
    {
        Address actuallen;
        Wlfs2FormatResponse r;

        if (Receive(formatConnection, (Address) &r, sizeof(r), &actuallen) != Success)
            errx("Communications failure during format\n");

        if (!clean_mode)
        {
            if (r.str[0] == '\0')
            {
                if (r.str[1])
                    printf("\nFormat succeeded\n");
                else
                    errx("\nFormat failed\n");

                break;
            }
        }
        else
        {
            printf("\nDone cleaning\n");
            break;
        }

        printf("%s", r.str);
    }

    fflush(stdout);

    /* We're done now if in clean mode */
    if (clean_mode)
        return 0;

    if (!automatic && !prepare_fs)
    {
        char str[MAX_STRING_LEN];

        printf("\nDo you want to format this image with the FFS filesystem? (yes/no) [yes]: ");
        fflush(stdout);

        if (fgets(str, MAX_STRING_LEN, stdin) == NULL)
            errx("\nError while reading\n");

        if (tolower(str[0]) == 'n')
            prepare_fs = false;
        else
            prepare_fs = true;
    }


    if (prepare_fs)
    {
        int image_fd;
        char devname[MAX_STRING_LEN];
        struct disklabel label;
        char *newfs_argv[2];
        int retval;
        extern int newfs(int argc, char **argv);
        extern u_short dkcksum(struct disklabel * lp);

        printf("  Writing default disklabel\n");
        snprintf(devname, MAX_STRING_LEN, "WLFSDev%d", iodevicenum);

        /* Open the raw device */
        image_fd = do_device_open(devname, O_RDWR);

        if (image_fd < 0)
            errx("Failed to open FS device %s\n", devname);

        /* Get the default disklabel */
        if (ioctl(image_fd, DIOCGDEFLABEL, &label) < 0)
            errx("ioctl DIOCGDEFLABEL failed");

        /* Copy the whole-disk slice information into slice a */
        label.d_partitions[0]          = label.d_partitions[2];
        label.d_partitions[0].p_fstype = FS_BSDFFS;
        label.d_checksum               = 0;
        label.d_checksum               = dkcksum(&label);

        /* Write the disklabel out */
        if (ioctl(image_fd, DIOCWDINFO, &label) < 0)
            errx("ioctl DIOCWDINFO failed");

        /* Close the raw device */
        close(image_fd);

        /* Invoke newfs */
        printf("  Invoking newfs_ffs\n");
        snprintf(devname, MAX_STRING_LEN, "WLFSDev%d:a", iodevicenum);

        newfs_argv[0] = "newfs_ffs";
        newfs_argv[1] = devname;
        retval        = newfs(2, newfs_argv);

        if (retval != 0)
            errx("newfs_ffs failed.\n");
    }

    printf("\nFormat finished\n");

    fflush(stdout);

    return 0;
}


