/* $Id: wlfs2_format_main.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                         Copyright 2001-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <INTEGRITY.h>
#include <util/error_string.h>
#include <stdio.h>
#include "parseargs.h"

#define WLFS_FORMAT_STACK (96 * 1024)

extern int wlfs2_format_main(int argc, char *argv[]);

static int gargc;
static char **gargv;

static void taskentry(void)
{
    char *defargs = "";

    int retval;

    char *auto_argv[] = { "wlfs2_format", "-a", "-p", "-b", "20", "-s", "262080", "WLFSDev0" };

    if (gargc <= 1)
    {
        gargc = 8;
        gargv = auto_argv;
    }

    SetTaskStatusNotificationMask(CurrentTask(), ~((1 << StatException) | (1 << StatTerminated) | (1 << StatExited) | (1 << StatNoProcess)));

    /* If we were provided with arguments, use them.  Otherwise, ask
     * the user to enter them using stdin/stdout.
     */
    if (gargc > 1)
        retval = wlfs2_format_main(gargc, gargv);
    else
        retval = GetArgsAndInvokeFunction("wlfs2_format", defargs, wlfs2_format_main);

    Exit(retval);
}

int main(int argc, char *argv[])
{
    Task theTask;
    int done;
    Error e;
    Value exitval;
    extern MemoryRegionPool *__ghs_VirtualMemoryRegionPool;

    gargc = argc;
    gargv = argv;

    if (!__ghs_VirtualMemoryRegionPool)
        e = CreateANSICTask((Address) 100, (Address) taskentry, (Address) WLFS_FORMAT_STACK, "WlfsFormatter", &theTask);
    else
        e = CreateNPageProtectedTask((Address) 100, (Address) taskentry, (Address) WLFS_FORMAT_STACK, "WlfsFormatter", &theTask, 16 /* At least 64KB */);

    if (e)
    {
        printf("wlfs2_format error: failed to create task [%s]\n", ErrorString(e));
        exit(1);
    }

    RunTask(theTask);

    done = 0;

    while (!done)
    {
        /* Keep the initial task alive until the spawned task exits so
         * anything attached to the initial task won't get a false exit
         * condition.
         */
        Value status;
        SynchronousReceive((Connection) theTask, NULL);
        e = GetTaskStatus(theTask, &status, &exitval, NULL);

        if (e)
        {
            printf("WARNING: Failed to get status of spawned task [%s]\n", ErrorString(e));
            break;
        }

        switch (status)
        {
            case StatException:
                exitval = 1;
                done    = 1;
                break;

            case StatNoProcess:
            case StatTerminated:
                /* Unfortunately, we loose the exit value in this case */
                exitval = 0;

                /* fall through */

            case StatExited:
                done = 1;
                break;

            default:
                break;
        }
    }

    if (!__ghs_VirtualMemoryRegionPool)
        CloseANSICTask(theTask);
    else
        CloseProtectedTask(theTask);

    exit(exitval);
}
