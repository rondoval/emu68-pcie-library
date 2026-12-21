/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Broadcom STB PCIe host bridge registers that bcm2711.h does not name.
 * Names and values follow Linux drivers/pci/controller/pcie-brcmstb.c.
 * Registers only the BCM7712 family (the Pi 5's BCM2712) has are in
 * bcm2712_regs.h.
 */

#ifndef _BRCMSTB_REGS_H
#define _BRCMSTB_REGS_H

#include <bits.h>
#include <bcm2711.h>

/* Outbound (CPU to PCI) memory windows the bridge has */
#define BRCM_NUM_PCIE_OUT_WINS 4

/*
 * MDIO: the bridge's serial side bus to its PHY, driven through two
 * registers.  A packet names port, register and command; DATA_DONE flips when
 * the PHY has answered.
 */
#define MDIO_PORT0 0x0
#define MDIO_DATA_MASK 0x7fffffff
#define MDIO_PORT_MASK 0xf0000
#define MDIO_PORT_SHIFT 16
#define MDIO_REGAD_MASK 0xffff
#define MDIO_REGAD_SHIFT 0
#define MDIO_CMD_MASK 0xfff00000
#define MDIO_CMD_SHIFT 20
#define MDIO_CMD_READ 0x1
#define MDIO_CMD_WRITE 0x0
#define MDIO_DATA_DONE_MASK 0x80000000
#define MDIO_TIMEOUT_US 100
#define SET_ADDR_OFFSET 0x1f /* PHY register that selects the block the others address */

/* Spread-spectrum clocking, a block of PHY registers */
#define SSC_REGS_ADDR 0x1100
#define SSC_CNTL_OFFSET 0x2
#define SSC_CNTL_OVRD_EN_MASK 0x8000
#define SSC_CNTL_OVRD_VAL_MASK 0x4000
#define SSC_STATUS_OFFSET 0x1
#define SSC_STATUS_SSC_MASK 0x400
#define SSC_STATUS_PLL_LOCK_MASK 0x800

/*
 * Where devices send their MSI messages: an address just below 4 GiB, which
 * neither window of this stack reaches.  The bridge swallows a write there
 * and raises the slot the data names.
 */
#define BRCM_MSI_TARGET_ADDR_LT_4GB 0x0fffffffcULL
#define BRCM_MSI_SLOTS 32 /* bits of the MSI_INTR2 registers */

/* PCIE_EXT_CFG_INDEX: which function the configuration window shows */
#define EXT_CFG_INDEX_BUS_SHIFT 20
#define EXT_CFG_INDEX_DEVFN_SHIFT 12 /* device << 3 | function */

/* PCIE_MISC_MSI_BAR_CONFIG_LO: bit 0 switches message reception on */
#define MSI_BAR_CONFIG_LO_ENABLE BIT(0)

/* PCIE_MISC_PCIE_CTRL: link control */
#define PCIE_MISC_PCIE_CTRL 0x4064
#define PCIE_CTRL_L23_REQUEST_MASK BIT(0) /* ask the device to prepare for power-off */
#define PCIE_CTRL_PERSTB_MASK BIT(2)	  /* BCM7712 family: PERST#, 0 = asserted */

/* PCIE_MISC_PCIE_STATUS, beyond bcm2711.h's bits */
#define STATUS_PCIE_LINK_IN_L23_MASK BIT(6)

/* The SCB0 size field of MISC_CTRL holds log2(size) - 15 */
#define MISC_CTRL_SCB_SIZE_LOG2_BIAS 15

/* PCIE_RC_CFG_PRIV1_ID_VAL3: the class code the root port shows */
#define RC_CLASS_PCI_BRIDGE 0x060400

/* HARD_DEBUG, at a per-SoC offset (struct brcm_pcie_cfg): the CLKREQ# controls */
#define HARD_DEBUG_CLKREQ_DEBUG_ENABLE_MASK BIT(1)
#define HARD_DEBUG_REFCLK_OVRD_ENABLE_MASK BIT(16)
#define HARD_DEBUG_REFCLK_OVRD_OUT_MASK BIT(20)
#define HARD_DEBUG_L1SS_ENABLE_MASK BIT(21)
#define HARD_DEBUG_CLKREQ_MASK                                                  \
	(HARD_DEBUG_CLKREQ_DEBUG_ENABLE_MASK | HARD_DEBUG_REFCLK_OVRD_ENABLE_MASK | \
	 HARD_DEBUG_REFCLK_OVRD_OUT_MASK | HARD_DEBUG_L1SS_ENABLE_MASK)

/* Link timing */
#define BRCM_RESET_SETTLE_US 100   /* a reset line must stay put this long to count */
#define BRCM_PERST_TO_LINK_MS 100  /* PCIe CEM: wait after PERST# is released */
#define BRCM_LINK_WAIT_MS 100	   /* then poll this long for the link */
#define BRCM_LINK_POLL_MS 5
#define BRCM_L23_WAIT_MS 30		   /* for the device to acknowledge power-off */
#define BRCM_L23_POLL_MS 2

#endif /* _BRCMSTB_REGS_H */
