/* SPDX-License-Identifier: GPL-2.0-only */
/* What the BCM2712 file keeps per bridge (struct brcm_pcie.soc). */

#ifndef _BRCM_SOC_H
#define _BRCM_SOC_H

#include <exec/types.h>
#include <types.h>

struct brcm_soc
{
	u8 *rescal;		  /* the calibration block's registers, NULL if the device tree names none */
	u8 *bridge_reset; /* the bank of the SoC's reset controller that holds the bridge's line, NULL if none */
	u32 bridge_reset_bit;
	u8 *slot_power;	  /* the RP1 register block that drives the slot's power enable, NULL if not known */
	u32 num_lanes;	  /* "num-lanes", 0 if absent */
	BOOL has_qos_map; /* "brcm,fifo-qos-map" is present, */
	u8 qos_map[4];	  /* and its four priorities */
};

#endif /* _BRCM_SOC_H */
