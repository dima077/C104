/* $Id: format_protocol.h 108305 2008-05-29 23:56:26Z persson $ */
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

#ifndef I_FORMAT_PROTOCOL_H_
#define I_FORMAT_PROTOCOL_H_

#ifdef ENABLE_FORMAT

#include "wlfs.h"

#define FORMAT_RESPONSE_STRLEN 64

typedef enum Wlfs2FormatCommandEnum {
    Command_GetFlashInfo,
    Command_InitBadBlockSet,
    Command_AddToBadBlockSet,
    Command_Format,
    Command_Clean,
    Command_PrintBadBlocks,
} Wlfs2FormatCommand;

typedef struct Wlfs2FormatRequestStruct {
    Wlfs2FormatCommand cmd;
    union {
	Block bad_block;
	Boolean force_new_flash;
	struct {
	    LBN spareslots;
	    Block spareblocks;
	    Boolean use_existing_bad_blocks;
	} formatinfo;
    };
} Wlfs2FormatRequest;

typedef struct Wlfs2FormatReponseStruct {
    union {
	char str[FORMAT_RESPONSE_STRLEN];
	struct {
	    Block num_blocks;
	    FlashOffset data_size;
	    FlashOffset spare_size;
	    Block datasheet_maxbadblocks;
	    Boolean can_wlfs_open;
	    Block current_numbadblocks;
	    LBN   current_numspareslots;
	    Block current_numspareblocks;
	} flashinfo;
    };
} Wlfs2FormatResponse;


#endif /* ENABLE_FORMAT */

#endif /* I_FORMAT_PROTOCOL_H_ */
