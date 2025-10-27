/* $Id: nand.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                          Copyright 2004-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

/* Nand flash interface functions */

#include <INTEGRITY.h>
#include <string.h>
#include <stdlib.h>
#include "nand.h"

extern NandBoardInterface* __ghstable_nand_physical[];
static Boolean boardInterfacesInitialized = false;

/* Initializes all board interfaces in the BSP.  Should be called once before
   calling nand_initialize() or nand_initialize_by_name(). */
void nand_initialize_board_interfaces()
{
    NandBoardInterface* curDevice;
    int deviceNum;

    Assert(!boardInterfacesInitialized);

    deviceNum = 0;
    while((curDevice = __ghstable_nand_physical[deviceNum++]) != NULL)
    {
	curDevice->initialize(curDevice);
    }

    boardInterfacesInitialized = true;
}


/* Initializes a NAND part.  Tries to automatically detect the flash chip
   type. */
Error nand_initialize(NandPart* part, NandBoardInterface* physical)
{
    uint8_t manufacturer, device, buf[8];
    extern NandChipInterface* __ghstable_nand_chip[];
    NandChipInterface* curChip;
    int chipNum;
    const uint8_t readIDAddress = {0};

    Assert(boardInterfacesInitialized);
    (void)boardInterfacesInitialized; /* Suppress warning when !CHECKED_BUILD */

    /* Copy the physical interface data */
    part->physical = *physical;

    /* Enable the chip */
    nand_set_chip_enable(part, true);

    /* Send the Read ID command */
    nand_write_cmd(part, 0x90);
    nand_write_addr(part, &readIDAddress, 1);

    /* Get the manufacturer and device IDs */
    nand_read_data(part, buf, 8);  
    manufacturer = buf[0];
    device = buf[4];

    /* Disable the chip */
    nand_set_chip_enable(part, false);

    /* now search through the available chips for a match: */
    chipNum = 0;
    while((curChip = __ghstable_nand_chip[chipNum++]) != NULL)
    {
        if(curChip->is_match(curChip, manufacturer, device))
        {
            Error err;
            part->chip = *curChip;
            part->manufacturer_id = manufacturer;
            part->device_id = device;
            err = part->chip.initialize(part);
            if(err == Success)
                break;
        }
    }

    if(curChip == NULL)
        return Failure;
    else
        return Success;
}


NandBoardInterface* nand_get_board_interface_by_name(const char* nand_name)
{
    NandBoardInterface* curDevice;
    int deviceNum;
    
    Assert(boardInterfacesInitialized);

    deviceNum = 0;
    while((curDevice = __ghstable_nand_physical[deviceNum++]) != NULL)
    {
        if(curDevice->device_name &&
           0 == strcmp(nand_name, curDevice->device_name))
        {
	    return curDevice;
        }
    }
    return NULL;
}


Error nand_initialize_by_name(NandPart* part, const char* nand_name)
{
    NandBoardInterface* dev;

    dev=nand_get_board_interface_by_name(nand_name);
    if(dev)
	return nand_initialize(part, dev);
    else
	return Failure;
}
