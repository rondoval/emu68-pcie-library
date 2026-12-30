/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Registers only the BCM7712 family's PCIe bridge has; the Pi 5's BCM2712 is
 * of it.  Names and values follow Linux drivers/pci/controller/
 * pcie-brcmstb.c, drivers/reset/reset-brcmstb.c and reset-brcmstb-rescal.c.
 */

#ifndef _BCM2712_REGS_H
#define _BCM2712_REGS_H

#include <bits.h>

/* The offset of HARD_DEBUG in this family (struct brcm_pcie_cfg.hard_debug) */
#define BCM2712_PCIE_MISC_HARD_DEBUG 0x4304

/* Root port capabilities the bridge lets software override */
#define PCIE_RC_CFG_PRIV1_LINK_CAPABILITY_MAX_LINK_WIDTH_MASK 0x1f0
#define PCIE_RC_CFG_PRIV1_ROOT_CAP 0x04f8
#define PCIE_RC_CFG_PRIV1_ROOT_CAP_L1SS_MODE_MASK 0xf8
#define ROOT_CAP_L1SS_MODE_NONE 2 /* advertise no L1 substates */

/* PHY control */
#define PCIE_RC_PL_REG_PHY_CTL_1 0x1804
#define PCIE_RC_PL_REG_PHY_CTL_1_REG_P2_POWERDOWN_ENA_NOSYNC_MASK 0x8
#define PCIE_RC_PL_PHY_CTL_15 0x184c
#define PCIE_RC_PL_PHY_CTL_15_PM_CLK_PERIOD_MASK 0xff
#define PM_CLK_PERIOD_54MHZ 0x12 /* 18.52 ns, in ns, rounded down */

/* The last link-training states the port went through, newest first */
#define PCIE_RC_PL_LTSSM_HIST(n) (0x1cec + (n) * 4)
#define LTSSM_HIST_WORDS 4

/* Configuration request retry timeout, in 750 MHz clocks */
#define PCIE_MISC_RC_CONFIG_RETRY_TIMEOUT 0x405c
#define RC_CONFIG_RETRY_TIMEOUT_240MS 0x0aba0000

#define PCIE_MISC_CTRL_1 0x40a0
#define PCIE_MISC_CTRL_1_EN_VDM_QOS_CONTROL_MASK BIT(5)

/*
 * UBUS is the SoC-side bus of this bridge family, joined to the SoC's AXI bus
 * by a bridge of its own.  These registers govern that join.
 */
#define PCIE_MISC_UBUS_CTRL 0x40a4
#define PCIE_MISC_UBUS_CTRL_UBUS_PCIE_REPLY_ERR_DIS_MASK BIT(13)
#define PCIE_MISC_UBUS_CTRL_UBUS_PCIE_REPLY_DECERR_DIS_MASK BIT(19)
#define PCIE_MISC_UBUS_TIMEOUT 0x40a8
#define UBUS_TIMEOUT_250MS 0x0b2d0000 /* in 750 MHz clocks */

/*
 * Inbound windows.  The family has ten (RC_BAR1..10) where the BCM2711 has
 * three, and each has a UBUS remap register pair beside its CONFIG pair: the
 * CPU address the window's start maps to, and bit 0 to enable the access.
 */
#define BCM2712_NUM_INBOUND_WINS 10
#define PCIE_MISC_RC_BAR4_CONFIG_LO 0x40d4
#define PCIE_MISC_UBUS_BAR1_CONFIG_REMAP 0x40ac
#define PCIE_MISC_UBUS_BAR4_CONFIG_REMAP 0x410c
#define UBUS_BAR_CONFIG_REMAP_ACCESS_EN_MASK BIT(0)
#define UBUS_BAR_CONFIG_REMAP_ADDR_MASK 0xfffff000
#define RC_BAR_CONFIG_LO_SIZE_MASK 0x1f

/* CONFIG_LO of inbound window @bar (1..10); CONFIG_HI is 4 above */
#define PCIE_MISC_RC_BAR_CONFIG_LO(bar) \
	((bar) <= 3 ? PCIE_MISC_RC_BAR1_CONFIG_LO + 8 * ((bar) - 1) : PCIE_MISC_RC_BAR4_CONFIG_LO + 8 * ((bar) - 4))
/* UBUS remap LO of inbound window @bar; HI is 4 above */
#define PCIE_MISC_UBUS_BAR_CONFIG_REMAP(bar) \
	((bar) <= 3 ? PCIE_MISC_UBUS_BAR1_CONFIG_REMAP + 8 * ((bar) - 1) : PCIE_MISC_UBUS_BAR4_CONFIG_REMAP + 8 * ((bar) - 4))
#define BRCM_INBOUND_BAR_IN_USE 2 /* the window for the RAM, which brcmstb.c programs */
#define BCM2712_MESSAGE_BAR 3	  /* the window to the interrupt controller that receives the messages */

/*
 * Quality of service on the AXI side: the bridge can give each PCIe traffic
 * class a bus priority that depends on how full its queue is.
 */
#define PCIE_MISC_TC_QUEUE_TO_QOS_MAP(tc) (0x4160 - (tc) * 4)
#define PCIE_TRAFFIC_CLASSES 8
#define PCIE_MISC_AXI_INTF_CTRL 0x416c
#define AXI_EN_RCLK_QOS_ARRAY_FIX BIT(13)
#define AXI_EN_QOS_UPDATE_TIMING_FIX BIT(12)
#define AXI_DIS_QOS_GATING_IN_MASTER BIT(11)
#define AXI_REQFIFO_EN_QOS_PROPAGATION BIT(7)
#define AXI_MASTER_MAX_OUTSTANDING_REQUESTS_MASK 0x3f
#define AXI_MAX_OUTSTANDING_THROTTLED 15
#define PCIE_MISC_AXI_READ_ERROR_DATA 0x4170

/* The SoC's reset controller ("brcm,brcmstb-reset"): banks of three registers */
#define SW_INIT_SET 0x00
#define SW_INIT_CLEAR 0x04
#define SW_INIT_BANK_SIZE 0x18
#define SW_INIT_BIT(id) BIT((id) & 0x1f)
#define SW_INIT_BANK(id) ((id) >> 5)

/* The calibration block ("brcm,bcm7216-pcie-sata-rescal") */
#define BRCM_RESCAL_START 0x0
#define BRCM_RESCAL_START_BIT BIT(0)
#define BRCM_RESCAL_STATUS 0x8
#define BRCM_RESCAL_STATUS_BIT BIT(0)
#define BRCM_RESCAL_RUN_US 200 /* shortest time a calibration is given */
#define BRCM_RESCAL_TIMEOUT_US 1000

/*
 * The PHY's PLL, set up for the Pi 5's 54 MHz reference clock: PHY register
 * block 0x1600, then register and value.  From Linux,
 * brcm_pcie_post_setup_bcm2712().
 */
#define PLL_REGS_ADDR 0x1600
#define PLL_SETTLE_US 200

/*
 * The slot's power, on the Raspberry Pi 5 and the Compute Module 5 (CM5).
 *
 * Pin PWR_EN of the FPC connector switches the supply of the board plugged
 * into it.  The Pi 5 drives it from GPIO 28 of the RP1, its I/O chip, and the
 * Pi's bootloader sets the pin up as an output and switches it on.  The CM5's
 * device tree names the same pin PCIE_PWR_EN; what it switches there is up to
 * the carrier board.  (The Pi 5's tree calls it PCIE_RP1_WAKE.)
 *
 * The RP1's GPIOs come in banks; bank 1 holds GPIO 28 to 33.  A bank has a
 * block that selects each pin's function (IO_BANK) and one that drives the
 * pins used as plain GPIOs (SYS_RIO).  Every RP1 register has aliases that
 * set or clear the bits written as 1 and leave the rest alone, so a pin is
 * switched with one write and no read: nothing can race with it.
 */
#define PI5_BOARD_COMPATIBLE "raspberrypi,5-model-b"
#define CM5_BOARD_COMPATIBLE "raspberrypi,5-compute-module"
#define RP1_GPIO_COMPATIBLE "raspberrypi,rp1-gpio"
/* The node's "reg" entries: IO_BANK of all banks, then their SYS_RIO, then the pads */
#define RP1_GPIO_REG_IO_BANK 0
#define RP1_GPIO_REG_SYS_RIO 1
#define RP1_GPIO_BANK_SIZE 0x4000UL /* one bank's part of such an entry */
#define RP1_REG_SET 0x2000 /* alias: set the bits written as 1 */
#define RP1_REG_CLR 0x3000 /* alias: clear them */
#define RP1_IO_CTRL(pin) ((pin) * 8UL + 4UL)
#define RP1_IO_CTRL_FUNCSEL_MASK 0x1fUL
#define RP1_IO_CTRL_FUNCSEL_SYS_RIO 5 /* the pin is a plain GPIO */
#define RP1_RIO_OUT 0x0
#define RP1_RIO_OE 0x4
#define PI5_SLOT_PWR_EN BIT(0) /* GPIO 28 is pin 0 of bank 1 */
#define PI5_SLOT_PWR_EN_PIN 0UL
#define PI5_SLOT_PWR_EN_GPIO 28 /* the same pin, as the device tree counts */

#define SLOT_POWER_OFF_MS 100 /* long enough to restart a device; tested with 100 and 500 */
#define SLOT_POWER_ON_MS 100  /* PCIe CEM: power must be stable this long before PERST# is released */

#endif /* _BCM2712_REGS_H */
