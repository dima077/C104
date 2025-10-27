/* $Id: wlfs2iodev.h 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */


#ifndef I_WLFS2IODEV_H_
#define I_WLFS2IODEV_H_

#include "format_protocol.h"

#define MAX_NUM_WLFS2_DEVICES 16

typedef enum {
    Request_ReadBlock,
    Request_WriteBlock,
    Request_ReadBuffers,
    Request_WriteBuffers,
} RequestType;

typedef struct RequestStruct {
    RequestType	type;
    union {
	struct {
	    Value BlockType;
	    Value BlockNumber;
	    Address First;
	    Address Length;
	} readblock;
	struct {
	    Value BlockType;
	    Value BlockNumber;
	    Address First;
	    Address Length;
	} writeblock;
	struct {
	    Value BlockType;
	    Value BlockNumber;
	    Address TheAddress;
	    Address Length;
	} readbuffers;
	struct {
	    Value BlockType;
	    Value BlockNumber;
	    Address TheAddress;
	    Address Length;
	} writebuffers;
    };
} Request;

#define NUM_STATUS 4

typedef struct ResetInfoStruct {
    Value reserved;
    Object (*handler)(Value, Value *, Buffer **);
    struct WlfsDeviceStruct* dev;
} ResetInfo;

#define MAX_NAME_LENGTH 16
#define FORMAT_REQUEST_BUFFERS 1

typedef enum IOTaskStatusEnum {
    BEFORE_CRITICAL_SECTION,
    IN_CRITICAL_SECTION,
    AFTER_CRITICAL_SECTION
} IOTaskStatus;

typedef struct WlfsDeviceStruct {
    struct IODeviceVectorStruct iodev;
    char        iodev_name[MAX_NAME_LENGTH];

    int         device_num;
    
    Semaphore	ioTaskSignal;
    Activity	requestActivity;
    Task	ioTask;
    char        ioTask_name[MAX_NAME_LENGTH];
    Address	requestsPending;
    Request	request;
    Boolean	notify;
    Boolean	initialized;
    Boolean	notify_on_initialize;

    Semaphore	reset_sem;
    Activity	reset_act;
    ResetInfo   reset_info;

    volatile IOTaskStatus task_status;
    volatile Boolean      received_reset;

    Clock	gc_timer_clock;
    Activity	gc_timer_act;

    FlashDevice*flash_device;
    WlfsImage*	wlfs_image;

    InterruptStatus	StatusArray[NUM_STATUS];
    Value		StatusPost;
    Value		StatusAck;

    Value	reads;
    Value	writes;
    Value	buffer_reads;
    Value	block_reads;
    Value	buffer_writes;
    Value	block_writes;
    Value	surface_blocks;

#ifdef ENABLE_FORMAT
    /* Members that are only used when formatting is enabled */
    Connection	formatConnection;
    Activity	formatActivity;
    Buffer	formatBuffers[FORMAT_REQUEST_BUFFERS];
    Wlfs2FormatRequest	formatRequest;
    Wlfs2FormatResponse formatResponse;
    Boolean	sending_response;
    BlockSet	bad_blocks;
    Boolean	format_in_progress;
#endif
} WlfsDevice;


/* Functions provided in wlfs2formatdev.c, which is not included in the
   -noformat version of wlfs2: */
#ifdef ENABLE_FORMAT
extern void wlfs2_formatdev_init(WlfsDevice *dev);
extern void wlfs2_handle_format_request(WlfsDevice *dev);
#endif

/* Functions provided in wlfs2iodev.c */
extern WlfsImage* wlfs2_mkflashdev(WlfsDevice *dev);



#endif /* I_WLFS2IODEV_H_ */
