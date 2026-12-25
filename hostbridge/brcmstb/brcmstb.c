// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom STB PCIe host bridge: bring-up, shutdown, configuration access.
 *
 * Copyright (C) 2020 Samsung Electronics Co., Ltd.
 *
 * Based on upstream Linux kernel driver:
 * drivers/pci/controller/pcie-brcmstb.c
 * Copyright (C) 2009 - 2017 Broadcom
 *
 * Based driver by Nicolas Saenz Julienne
 * Copyright (C) 2020 Nicolas Saenz Julienne <nsaenzjulienne@suse.de>
 *
 * brcm_pcie_attach() is the bring-up, one short step after the other in the
 * order Linux uses; each step names the Linux function it follows.  What a
 * SoC does differently comes from brcm_pcie_soc (brcmstb.h).
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#include <clib/devicetree_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <proto/exec.h>
#include <proto/devicetree.h>
#endif

#include <exec/memory.h>
#include <libraries/pci_constants.h>

#include <brcmstb.h>
#include <bits.h>
#include <debug.h>
#include <devtree.h>
#include <errors.h>
#include <iomem.h>
#include <timing.h>

/* The register at @offset of the bridge's register file */
static inline void *brcm_reg(const struct brcm_pcie *pcie, u32 offset)
{
	return pcie->reg_base + offset;
}

/* A register of the root port's PCI Express capability */
static inline void *brcm_cap_reg(const struct brcm_pcie *pcie, u32 offset)
{
	return pcie->reg_base + BRCM_PCIE_CAP_REGS + offset;
}

/* ---- link state ---- */

/*
 * The link is up when both layers say so: the physical one (the lanes are
 * trained) and the data link one (the two ends have exchanged flow control).
 */
BOOL brcm_pcie_link_up(const struct brcm_pcie *pcie)
{
	u32 status = mmio_read32(brcm_reg(pcie, PCIE_MISC_PCIE_STATUS));

	return (status & STATUS_PCIE_DL_ACTIVE_MASK) && (status & STATUS_PCIE_PHYLINKUP_MASK);
}

/*
 * The bridge can also be a PCIe endpoint; which it is comes from a strap.
 * Linux: brcm_pcie_rc_mode().
 */
static BOOL brcm_pcie_rc_mode(const struct brcm_pcie *pcie)
{
	return (mmio_read32(brcm_reg(pcie, PCIE_MISC_PCIE_STATUS)) & STATUS_PCIE_PORT_MASK) != 0;
}

/* ---- configuration access ---- */

/*
 * The root port's own configuration space is the start of the register file.
 * Everything behind it is reached through one 4 KiB window: the function is
 * written to an index register, and the window then shows its space.
 * Linux: brcm_pcie_map_bus().
 */
APTR brcm_pcie_map_config(struct brcm_pcie *pcie, ULONG bus, ULONG devfn)
{
	/* The root bus holds the root port and nothing else */
	if (bus == 0)
		return devfn == 0 ? pcie->reg_base : NULL;

	/* A link has one device at its far end, so bus 1 has only device 0 */
	if (bus == 1 && (devfn >> 3) != 0)
		return NULL;

	/* An access with the link down is a CPU abort on this hardware */
	if (!brcm_pcie_link_up(pcie))
		return NULL;

	mmio_write32((bus << EXT_CFG_INDEX_BUS_SHIFT) | (devfn << EXT_CFG_INDEX_DEVFN_SHIFT), brcm_reg(pcie, PCIE_EXT_CFG_INDEX));
	return brcm_reg(pcie, PCIE_EXT_CFG_DATA);
}

/* ---- MDIO: registers of the PHY ---- */

static u32 brcm_pcie_mdio_form_pkt(u32 port, u32 regad, u32 cmd)
{
	u32 pkt;

	pkt = (port << MDIO_PORT_SHIFT) & MDIO_PORT_MASK;
	pkt |= (regad << MDIO_REGAD_SHIFT) & MDIO_REGAD_MASK;
	pkt |= (cmd << MDIO_CMD_SHIFT) & MDIO_CMD_MASK;

	return pkt;
}

s32 brcm_pcie_mdio_read(struct brcm_pcie *pcie, u32 port, u32 regad, u32 *val)
{
	mmio_write32(brcm_pcie_mdio_form_pkt(port, regad, MDIO_CMD_READ), brcm_reg(pcie, PCIE_RC_DL_MDIO_ADDR));
	mmio_read32(brcm_reg(pcie, PCIE_RC_DL_MDIO_ADDR));

	u32 data = mmio_poll_timeout(&pcie->clock, brcm_reg(pcie, PCIE_RC_DL_MDIO_RD_DATA), MDIO_DATA_DONE_MASK, MDIO_DATA_DONE_MASK,
								 MDIO_TIMEOUT_US);
	*val = data & MDIO_DATA_MASK;

	return (data & MDIO_DATA_DONE_MASK) ? 0 : -ETIMEDOUT;
}

s32 brcm_pcie_mdio_write(struct brcm_pcie *pcie, u32 port, u32 regad, u16 wrdata)
{
	mmio_write32(brcm_pcie_mdio_form_pkt(port, regad, MDIO_CMD_WRITE), brcm_reg(pcie, PCIE_RC_DL_MDIO_ADDR));
	mmio_read32(brcm_reg(pcie, PCIE_RC_DL_MDIO_ADDR));
	mmio_write32(MDIO_DATA_DONE_MASK | wrdata, brcm_reg(pcie, PCIE_RC_DL_MDIO_WR_DATA));

	/* DATA_DONE is written as 1 and reads 0 once the PHY took the value */
	u32 data = mmio_poll_timeout(&pcie->clock, brcm_reg(pcie, PCIE_RC_DL_MDIO_WR_DATA), MDIO_DATA_DONE_MASK, 0, MDIO_TIMEOUT_US);

	return (data & MDIO_DATA_DONE_MASK) ? -ETIMEDOUT : 0;
}

/* ---- bring-up steps, in order ---- */

/*
 * Reset the bridge logic and hold the device in reset, so that neither keeps
 * anything of what the firmware or an earlier run set up.
 *
 * PERST# is the bus's reset line to the device.  Where its control bit is a
 * register of the bridge itself, it cannot be written while the bridge is in
 * reset: it is asserted before, and again after in case the reset released it.
 * Linux: the start of brcm_pcie_setup().
 */
static void brcm_pcie_reset(struct brcm_pcie *pcie)
{
	const BOOL perst_in_bridge = (brcm_pcie_soc.quirks & BRCM_QUIRK_PERST_IN_BRIDGE) != 0;

	if (perst_in_bridge)
		brcm_pcie_soc.perst(pcie, TRUE);
	brcm_pcie_soc.bridge_reset(pcie, TRUE);
	if (!perst_in_bridge)
		brcm_pcie_soc.perst(pcie, TRUE);

	delay_us(&pcie->clock, BRCM_RESET_SETTLE_US); /* so that the reset does not look like a glitch */

	brcm_pcie_soc.bridge_reset(pcie, FALSE);
	if (perst_in_bridge)
		brcm_pcie_soc.perst(pcie, TRUE);
}

/*
 * Switch the SerDes on.  The SerDes is the analogue transceiver of the lanes;
 * IDDQ is its power-down input.
 */
static void brcm_pcie_serdes_on(struct brcm_pcie *pcie)
{
	mmio_clear32(brcm_reg(pcie, brcm_pcie_soc.hard_debug), PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);
	delay_us(&pcie->clock, BRCM_RESET_SETTLE_US); /* until it is stable */
}

/*
 * How the bridge talks to the SoC's memory bus (SCB): access enabled,
 * unsupported configuration requests answered instead of faulted, the burst
 * size, and the two read-completion-boundary modes Linux sets.
 */
static void brcm_pcie_setup_misc_ctrl(struct brcm_pcie *pcie)
{
	mmio_update32(brcm_reg(pcie, PCIE_MISC_MISC_CTRL), MISC_CTRL_MAX_BURST_SIZE_MASK,
				  MISC_CTRL_SCB_ACCESS_EN_MASK | MISC_CTRL_CFG_READ_UR_MODE_MASK |
					  mask_insert(brcm_pcie_soc.max_burst, MISC_CTRL_MAX_BURST_SIZE_MASK) |
					  MISC_CTRL_PCIE_RCB_MPS_MODE_MASK | MISC_CTRL_PCIE_RCB_64B_MODE_MASK);
}

/*
 * The SIZE field of an inbound window's CONFIG_LO register is not linear.
 * Linux: brcm_pcie_encode_ibar_size().
 */
static u32 brcm_pcie_encode_ibar_size(u64 size)
{
	u32 log2_in = log2_floor_u64(size);

	if (log2_in >= 12 && log2_in <= 15)
		/* Covers 4KB to 32KB (inclusive) */
		return (log2_in - 12U) + 0x1cU;
	else if (log2_in >= 16 && log2_in <= 36)
		/* Covers 64KB to 64GB, (inclusive) */
		return log2_in - 15U;

	/* Something is awry so disable */
	return 0;
}

/*
 * Program the inbound window: the CPU memory a device may read and write
 * (DMA), and where it lies in PCI address space.
 *
 * The bridge calls its inbound windows RC_BAR1..3.  This stack uses one,
 * RC_BAR2, and switches the other two off.  The window's place in PCI space
 * is the difference between its bus and CPU addresses, its size a power of
 * two.  SoCs with a UBUS bridge finish the job in post_setup().
 * Linux: set_inbound_win_registers().
 */
static void brcm_pcie_setup_inbound(struct brcm_pcie *pcie)
{
	u64 offset = brcm_window_u64(pcie->inbound.pw_BusAddr) - brcm_window_u64(pcie->inbound.pw_CPUAddr);
	u64 size = round_up_pow2_u64(brcm_window_u64(pcie->inbound.pw_Size));

	u32 lo = u64_lo32(offset);
	u32_update_mask(&lo, brcm_pcie_encode_ibar_size(size), RC_BAR2_CONFIG_LO_SIZE_MASK);
	mmio_write32(lo, brcm_reg(pcie, PCIE_MISC_RC_BAR2_CONFIG_LO));
	mmio_write32(u64_hi32(offset), brcm_reg(pcie, PCIE_MISC_RC_BAR2_CONFIG_HI));

	/* The size of the memory behind the window, for the bridge's first
	 * memory controller (SCB0), where the SoC has such a field */
	if (!(brcm_pcie_soc.quirks & BRCM_QUIRK_NO_SCB_SIZE))
		mmio_update32(brcm_reg(pcie, PCIE_MISC_MISC_CTRL), MISC_CTRL_SCB0_SIZE_MASK,
					  mask_insert(log2_floor_u64(size) - MISC_CTRL_SCB_SIZE_LOG2_BIAS, MISC_CTRL_SCB0_SIZE_MASK));

	mmio_clear32(brcm_reg(pcie, PCIE_MISC_RC_BAR1_CONFIG_LO), RC_BAR1_CONFIG_LO_SIZE_MASK);
	mmio_clear32(brcm_reg(pcie, PCIE_MISC_RC_BAR3_CONFIG_LO), RC_BAR3_CONFIG_LO_SIZE_MASK);
}

/*
 * Program one outbound window: a range of CPU addresses that the bridge
 * forwards to the bus as a range of PCI addresses.  The CPU side is given as
 * base and limit in MiB, split over three registers.
 * Linux: brcm_pcie_set_outbound_win().
 */
static void brcm_pcie_set_outbound_win(struct brcm_pcie *pcie, u32 win, u64 cpu_addr, u64 pcie_addr, u64 size)
{
	mmio_write32(u64_lo32(pcie_addr), brcm_reg(pcie, PCIE_MEM_WIN0_LO(win)));
	mmio_write32(u64_hi32(pcie_addr), brcm_reg(pcie, PCIE_MEM_WIN0_HI(win)));

	u32 base_mb = (u32)(cpu_addr / SZ_1M);
	u32 limit_mb = (u32)((cpu_addr + size - 1) / SZ_1M);

	/* The low 12 bits of both */
	u32 tmp = mmio_read32(brcm_reg(pcie, PCIE_MEM_WIN0_BASE_LIMIT(win)));
	u32_update_mask(&tmp, base_mb, MEM_WIN0_BASE_LIMIT_BASE_MASK);
	u32_update_mask(&tmp, limit_mb, MEM_WIN0_BASE_LIMIT_LIMIT_MASK);
	mmio_write32(tmp, brcm_reg(pcie, PCIE_MEM_WIN0_BASE_LIMIT(win)));

	/* and the bits above them */
	mmio_update32(brcm_reg(pcie, PCIE_MEM_WIN0_BASE_HI(win)), MEM_WIN0_BASE_HI_BASE_MASK,
				  mask_insert(base_mb >> MEM_WIN0_BASE_LIMIT_BASE_HI_SHIFT, MEM_WIN0_BASE_HI_BASE_MASK));
	mmio_update32(brcm_reg(pcie, PCIE_MEM_WIN0_LIMIT_HI(win)), PCIE_MEM_WIN0_LIMIT_HI_LIMIT_MASK,
				  mask_insert(limit_mb >> MEM_WIN0_BASE_LIMIT_BASE_HI_SHIFT, PCIE_MEM_WIN0_LIMIT_HI_LIMIT_MASK));
}

/* Program every outbound memory window the SoC file described. */
static void brcm_pcie_setup_outbound(struct brcm_pcie *pcie)
{
	for (u32 win = 0; win < pcie->hb.hb_OutboundCount; win++)
	{
		const struct PCIWindow *w = &pcie->outbound[win];

		brcm_pcie_set_outbound_win(pcie, win, brcm_window_u64(w->pw_CPUAddr), brcm_window_u64(w->pw_BusAddr),
								   brcm_window_u64(w->pw_Size));
	}
}

/*
 * What the root port shows of itself in its configuration space, and the
 * state of the MSI demux before anyone uses it.
 */
static void brcm_pcie_setup_root_port(struct brcm_pcie *pcie)
{
	/* The class of a PCI-to-PCI bridge; the reset value is an endpoint's */
	mmio_update32(brcm_reg(pcie, PCIE_RC_CFG_PRIV1_ID_VAL3), PCIE_RC_CFG_PRIV1_ID_VAL3_CLASS_CODE_MASK,
				  RC_CLASS_PCI_BRIDGE);

	/* Data crosses the inbound window in little-endian order */
	mmio_update32(brcm_reg(pcie, PCIE_RC_CFG_VENDOR_VENDOR_SPECIFIC_REG1),
				  PCIE_RC_CFG_VENDOR_VENDOR_SPECIFIC_REG1_ENDIAN_MODE_BAR2_MASK, VENDOR_SPECIFIC_REG1_LITTLE_ENDIAN);

	/* Every MSI slot masked and nothing pending, until brcm_irq_open() */
	mmio_write32(0xffffffff, brcm_reg(pcie, PCIE_MSI_INTR2_MASK_SET));
	mmio_write32(0xffffffff, brcm_reg(pcie, PCIE_MSI_INTR2_CLR));
}

/*
 * Limit the link to a PCIe generation (1 = 2.5, 2 = 5, 3 = 8 GT/s), in what
 * the port advertises and in what it aims for.
 * Linux: brcm_pcie_set_gen().
 */
static void brcm_pcie_set_gen(struct brcm_pcie *pcie, u32 gen)
{
	mmio_update32(brcm_reg(pcie, PCIE_RC_CFG_PRIV1_LINK_CAPABILITY), PCI_EXP_LNKCAP_SLS, gen);
	mmio_update16(brcm_cap_reg(pcie, PCI_EXP_LNKCTL2), PCI_EXP_LNKCTL2_TLS, (u16)gen);
}

/*
 * Release the device from reset and wait for the link.
 * Linux: brcm_pcie_start_link().
 */
static BOOL brcm_pcie_start_link(struct brcm_pcie *pcie)
{
	if (pcie->gen)
		brcm_pcie_set_gen(pcie, pcie->gen);

	brcm_pcie_soc.perst(pcie, FALSE);
	delay_ms(&pcie->clock, BRCM_PERST_TO_LINK_MS);

	for (u32 waited = 0; waited < BRCM_LINK_WAIT_MS && !brcm_pcie_link_up(pcie); waited += BRCM_LINK_POLL_MS)
		delay_ms(&pcie->clock, BRCM_LINK_POLL_MS);

	return brcm_pcie_link_up(pcie);
}

/*
 * Spread-spectrum clocking: the PHY wobbles the link's clock a little to
 * spread its radio emissions.  Switched on through the PHY's registers, then
 * checked: the PLL must have locked with it.
 * Linux: brcm_pcie_set_ssc().
 */
static s32 brcm_pcie_set_ssc(struct brcm_pcie *pcie)
{
	u32 tmp;
	s32 ret = brcm_pcie_mdio_write(pcie, MDIO_PORT0, SET_ADDR_OFFSET, SSC_REGS_ADDR);
	if (ret < 0)
		return ret;

	ret = brcm_pcie_mdio_read(pcie, MDIO_PORT0, SSC_CNTL_OFFSET, &tmp);
	if (ret < 0)
		return ret;

	tmp |= SSC_CNTL_OVRD_EN_MASK | SSC_CNTL_OVRD_VAL_MASK;
	ret = brcm_pcie_mdio_write(pcie, MDIO_PORT0, SSC_CNTL_OFFSET, (u16)tmp);
	if (ret < 0)
		return ret;

	delay_ms(&pcie->clock, 1);
	ret = brcm_pcie_mdio_read(pcie, MDIO_PORT0, SSC_STATUS_OFFSET, &tmp);
	if (ret < 0)
		return ret;

	return (tmp & SSC_STATUS_SSC_MASK) && (tmp & SSC_STATUS_PLL_LOCK_MASK) ? 0 : -EIO;
}

/*
 * What follows a link that came up.
 * Linux: the end of brcm_pcie_start_link().
 */
static void brcm_pcie_link_is_up(struct brcm_pcie *pcie)
{
	if (brcm_pcie_soc.link_up)
		brcm_pcie_soc.link_up(pcie);

	BOOL ssc = FALSE;
	if (pcie->ssc && !(brcm_pcie_soc.quirks & BRCM_QUIRK_NO_SSC))
	{
		ssc = brcm_pcie_set_ssc(pcie) == 0;
		if (!ssc)
			Kprintf("[pcie] %s: failed attempt to enter SSC mode\n", pcie->hb.hb_Name);
	}

	u16 lnksta = mmio_read16(brcm_cap_reg(pcie, PCI_EXP_LNKSTA));
	Kprintf("[pcie] %s: link up, generation %ld, x%ld%s\n", pcie->hb.hb_Name, (ULONG)(lnksta & PCI_EXP_LNKSTA_CLS),
			(ULONG)mask_extract(lnksta, PCI_EXP_LNKSTA_NLW), ssc ? ", SSC" : "");
	(void)ssc; /* both only logged: unused when the build prints nothing */
	(void)lnksta;
}

/*
 * Root port settings that a reset of the link (PERST#) puts back, so they are
 * made last.
 */
static void brcm_pcie_setup_root_port_late(struct brcm_pcie *pcie)
{
	/*
	 * Configuration request retry status (CRS): a device that is still
	 * starting answers "retry".  With software visibility the root port
	 * passes that on as a special vendor ID instead of retrying by itself
	 * for as long as it takes.
	 */
	if (mmio_read16(brcm_cap_reg(pcie, PCI_EXP_RTCAP)) & PCI_EXP_RTCAP_CRSVIS)
		mmio_set16(brcm_cap_reg(pcie, PCI_EXP_RTCTL), PCI_EXP_RTCTL_CRSSVE);

	/* The root port advertises no link power saving (ASPM); see AGENTS.md */
	mmio_clear32(brcm_reg(pcie, PCIE_RC_CFG_PRIV1_LINK_CAPABILITY), LINK_CAPABILITY_ASPM_SUPPORT_MASK);
}

/* ---- shutdown steps ---- */

/*
 * Tell the device its power is about to go: the port sends PME_Turn_Off and
 * the link enters L2/L3 when the device has acknowledged.
 * Linux: brcm_pcie_enter_l23().
 */
static void brcm_pcie_enter_l23(struct brcm_pcie *pcie)
{
	mmio_set32(brcm_reg(pcie, PCIE_MISC_PCIE_CTRL), PCIE_CTRL_L23_REQUEST_MASK);

	for (u32 waited = 0; waited < BRCM_L23_WAIT_MS; waited += BRCM_L23_POLL_MS)
	{
		if (mmio_read32(brcm_reg(pcie, PCIE_MISC_PCIE_STATUS)) & STATUS_PCIE_LINK_IN_L23_MASK)
			break;
		delay_ms(&pcie->clock, BRCM_L23_POLL_MS);
	}

	mmio_clear32(brcm_reg(pcie, PCIE_MISC_PCIE_CTRL), PCIE_CTRL_L23_REQUEST_MASK);
}

/*
 * Power the port down: the device in reset, the SerDes off, and the bridge
 * in reset where that harms nothing else.
 * Linux: brcm_pcie_turn_off().
 */
static void brcm_pcie_turn_off(struct brcm_pcie *pcie)
{
	if ((brcm_pcie_soc.quirks & BRCM_QUIRK_L23_ON_DETACH) && brcm_pcie_link_up(pcie))
		brcm_pcie_enter_l23(pcie);

	brcm_pcie_soc.perst(pcie, TRUE);
	mmio_set32(brcm_reg(pcie, brcm_pcie_soc.hard_debug), PCIE_HARD_DEBUG_SERDES_IDDQ_MASK);

	if (!(brcm_pcie_soc.quirks & BRCM_QUIRK_KEEP_BRIDGE))
		brcm_pcie_soc.bridge_reset(pcie, TRUE);
}

/* ---- device tree ---- */

/* "interrupts" of a bridge's node: the first is the bridge's own, the second the MSI line */
#define BRCM_DT_INTERRUPT_MSI 1

void brcm_pcie_describe_interrupts(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	pcie->msi_gic_irq = DT_GetInterrupt(DeviceTreeBase, node, BRCM_DT_INTERRUPT_MSI);

	/* The bridges wire the pins alike for every device, so device 0 stands for all */
	for (u32 pin = 1; pin <= BRCM_INTX_PINS; pin++)
	{
		struct dt_interrupt line;

		pcie->pin_gic_irq[pin - 1] = DT_ResolvePciInterrupt(DeviceTreeBase, node, 0, pin, &line)
										 ? DT_GetGicNumber(DeviceTreeBase, &line)
										 : -1;
	}
}

/* ---- attach and detach ---- */

struct brcm_pcie *brcm_pcie_attach(struct ExecBase *SysBase, APTR node)
{
	APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
	if (DeviceTreeBase == NULL)
		return NULL;

	struct clock clock;
	if (!DT_GetClock(DeviceTreeBase, &clock))
	{
		Kprintf("[pcie] %s: no clock in the device tree to wait with\n", DT_GetKeyName(node));
		return NULL;
	}

	struct brcm_pcie *pcie = AllocMem(sizeof(*pcie), MEMF_CLEAR | MEMF_PUBLIC);
	if (pcie == NULL)
		return NULL;

	pcie->sysBase = SysBase;
	pcie->clock = clock;
	pcie->hb.hb_StructSize = sizeof(pcie->hb);
	pcie->hb.hb_FirstBus = 0;
	pcie->hb.hb_LastBus = 255;
	pcie->hb.hb_Outbound = pcie->outbound;
	pcie->hb.hb_Inbound = &pcie->inbound;
	pcie->hb.hb_InboundCount = 1;
	brcm_window_set_u64(pcie->hb.hb_MsgAddress, BRCM_MSI_TARGET_ADDR_LT_4GB);
	pcie->hb.hb_MsgData = (UWORD)PCIE_MISC_MSI_DATA_CONFIG_VAL_32;

	if (brcm_pcie_soc.describe(pcie, DeviceTreeBase, node) < 0)
		goto fail_free;

	if (brcm_pcie_soc.power_on && brcm_pcie_soc.power_on(pcie) < 0)
		goto fail_free;

	brcm_pcie_reset(pcie);
	brcm_pcie_serdes_on(pcie);
	brcm_pcie_setup_misc_ctrl(pcie);
	brcm_pcie_setup_inbound(pcie);

	if (!brcm_pcie_rc_mode(pcie))
	{
		Kprintf("[pcie] %s: the bridge is strapped as an endpoint\n", pcie->hb.hb_Name);
		goto fail_off;
	}

	brcm_pcie_setup_outbound(pcie);
	brcm_pcie_setup_root_port(pcie);

	if (brcm_pcie_soc.post_setup && brcm_pcie_soc.post_setup(pcie) < 0)
		goto fail_off;

	/* The MSI demux was added in revision 3.3; older bridges have another */
	pcie->hw_rev = mmio_read32(brcm_reg(pcie, PCIE_MISC_REVISION)) & PCIE_MISC_REVISION_MAJMIN_MASK;
	if (pcie->hw_rev < BRCM_PCIE_HW_REV_33)
	{
		Kprintf("[pcie] %s: bridge revision 0x%lx is older than 3.3, unsupported\n", pcie->hb.hb_Name, pcie->hw_rev);
		goto fail_off;
	}

	BOOL up = brcm_pcie_start_link(pcie);
	if (!up && brcm_pcie_soc.slot_power_cycle)
	{
		/* A device that has given up waiting answers again after a fresh power-on */
		brcm_pcie_soc.perst(pcie, TRUE);
		if (brcm_pcie_soc.slot_power_cycle(pcie))
			up = brcm_pcie_start_link(pcie);
	}
	if (!up && brcm_pcie_soc.no_link)
		brcm_pcie_soc.no_link(pcie);

	if (up)
		brcm_pcie_link_is_up(pcie);
	else if (brcm_pcie_soc.quirks & BRCM_QUIRK_EMPTY_SLOT_OK)
	{
		/* The root port stays, so that the bus shows as it is: empty.  The
		 * slot is held in reset; nothing is reached behind a link that is down. */
		Kprintf("[pcie] %s: no link: nothing in the slot, or it did not train\n", pcie->hb.hb_Name);
		brcm_pcie_soc.perst(pcie, TRUE);
	}
	else
	{
		Kprintf("[pcie] %s: link down\n", pcie->hb.hb_Name);
		goto fail_off;
	}

	brcm_pcie_setup_root_port_late(pcie);
	brcm_irq_open(pcie);
	return pcie;

fail_off:
	brcm_pcie_turn_off(pcie);
fail_free:
	FreeMem(pcie, sizeof(*pcie));
	return NULL;
}

void brcm_pcie_detach(struct brcm_pcie *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;

	brcm_irq_close(pcie);
	brcm_pcie_turn_off(pcie);
	FreeMem(pcie, sizeof(*pcie));
}
