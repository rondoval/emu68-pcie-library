// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm2712-pcie.hostbridge: the external PCIe port of the BCM2712 (Raspberry
 * Pi 5), the one on the board's FPC connector.
 *
 * The BCM2712 has three such bridges.  This module drives only the one Emu68
 * hands to the 68k (pcie1); pcie2 carries the RP1, which Emu68 itself runs
 * on, and is never touched.
 *
 * This file is what the BCM2712 does its own way, after Linux's
 * drivers/pci/controller/pcie-brcmstb.c (bcm2712_cfg); the bring-up is in
 * brcmstb.c.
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

#include <brcmstb.h>
#include <bcm2712_regs.h>
#include <pci_dt.h>
#include <bits.h>
#include <debug.h>
#include <devtree.h>
#include <errors.h>
#include <iomem.h>
#include <strutil.h>
#include <timing.h>

static inline void *brcm_reg(const struct brcm_pcie *pcie, u32 offset)
{
	return pcie->reg_base + offset;
}

/* ---- device tree: Emu68's part ---- */

/*
 * The BCM2712's peripherals lie above 4 GiB (0x10_0000_0000 and up).  Emu68
 * maps the spans the 68k needs into its 32-bit space and lists them as the
 * properties of /emu68/bcm2712-mmio, each
 *
 *   <CPU address (two cells)> <68k address> <size>
 *
 * The 68k address of a CPU address, or NULL when no span holds it.
 */
#define EMU68_MMIO_NODE "/emu68/bcm2712-mmio"
#define EMU68_MMIO_CELLS 4
#define EMU68_MMIO_RP1 "rp1" /* the span that holds the RP1's peripherals, from their start */

static u8 *bcm2712_cpu_to_68k(APTR DeviceTreeBase, u64 cpu_addr)
{
	APTR mmio = DT_OpenKey((CONST_STRPTR)EMU68_MMIO_NODE);
	u8 *virt = NULL;

	for (APTR prop = DT_GetProperty(mmio, NULL); prop != NULL && virt == NULL; prop = DT_GetProperty(mmio, prop))
	{
		if (DT_GetPropLen(prop) != EMU68_MMIO_CELLS * sizeof(__be32))
			continue;

		const __be32 *span = DT_GetPropValue(prop);
		u64 start = DT_GetNumber(span, 2);
		if (cpu_addr >= start && cpu_addr - start < be32(span[3]))
			virt = (u8 *)be32(span[2]) + (ULONG)(cpu_addr - start);
	}
	DT_CloseKey(mmio);
	return virt;
}

/*
 * The 68k address of a node's registers.  "reg" is an address on the node's
 * parent bus; the parent's "ranges" (records of <child address> <CPU
 * address> <size>) turns it into a CPU address, and Emu68's spans into the
 * 68k's.  One level of bus is enough for the nodes this file asks about.
 */
static u8 *bcm2712_node_registers(APTR DeviceTreeBase, APTR node)
{
	APTR bus = DT_GetParent(node);
	APTR reg_prop = DT_FindProperty(node, (CONST_STRPTR) "reg");
	APTR ranges_prop = DT_FindProperty(bus, (CONST_STRPTR) "ranges");
	if (reg_prop == NULL || ranges_prop == NULL)
		return NULL;

	const u32 child_cells = DT_GetPropertyValueULONG(DeviceTreeBase, bus, "#address-cells", 2);
	const u32 size_cells = DT_GetPropertyValueULONG(DeviceTreeBase, bus, "#size-cells", 1);
	const u32 cpu_cells = DT_GetPropertyValueULONG(DeviceTreeBase, DT_GetParent(bus), "#address-cells", 2);
	const u32 record_cells = child_cells + cpu_cells + size_cells;
	const u64 reg = DT_GetNumber(DT_GetPropValue(reg_prop), child_cells);

	const __be32 *record = DT_GetPropValue(ranges_prop);
	for (u32 left = DT_GetPropLen(ranges_prop) / sizeof(__be32); left >= record_cells; left -= record_cells)
	{
		u64 child = DT_GetNumber(record, child_cells);
		u64 size = DT_GetNumber(record + child_cells + cpu_cells, size_cells);
		if (reg >= child && reg - child < size)
			return bcm2712_cpu_to_68k(DeviceTreeBase, DT_GetNumber(record + child_cells, cpu_cells) + (reg - child));
		record += record_cells;
	}
	return NULL;
}

/*
 * The port Emu68 hands over: /emu68/bcm2712-pcie1 gives the 68k address of
 * the bridge's registers ("reg") and the one outbound window Emu68 mapped:
 * its CPU address ("bar-phys"), the PCI address to give it ("bar-bus"), and
 * where the 68k sees it and how long it is ("bar-virt").  The window is not
 * one of the firmware's "ranges": the outbound registers take any address,
 * and this one lies below 4 GiB on the PCI side, where a 32-bit BAR fits.
 */
#define EMU68_PCIE1_NODE "/emu68/bcm2712-pcie1"

static s32 bcm2712_describe_emu68(struct brcm_pcie *pcie, APTR DeviceTreeBase)
{
	APTR key = DT_OpenKey((CONST_STRPTR)EMU68_PCIE1_NODE);
	APTR reg = DT_FindProperty(key, (CONST_STRPTR) "reg");
	APTR virt = DT_FindProperty(key, (CONST_STRPTR) "bar-virt");
	APTR phys = DT_FindProperty(key, (CONST_STRPTR) "bar-phys");
	APTR bus = DT_FindProperty(key, (CONST_STRPTR) "bar-bus");
	DT_CloseKey(key);

	if (!reg || !virt || !phys || !bus || DT_GetPropLen(virt) < 2 * sizeof(__be32) ||
		DT_GetPropLen(phys) < 2 * sizeof(__be32) || DT_GetPropLen(bus) < 2 * sizeof(__be32))
		return -ENODEV; /* this Emu68 does not hand the port over */

	const __be32 *bar_virt = DT_GetPropValue(virt);
	pcie->reg_base = (u8 *)be32(*(const __be32 *)DT_GetPropValue(reg));

	struct PCIWindow *win = &pcie->outbound[0];
	win->pw_Flags = 0;
	brcm_window_set_u64(win->pw_BusAddr, DT_GetNumber(DT_GetPropValue(bus), 2));
	brcm_window_set_u64(win->pw_CPUAddr, DT_GetNumber(DT_GetPropValue(phys), 2));
	brcm_window_set_u64(win->pw_Size, be32(bar_virt[1]));
	win->pw_Virtual = (APTR)be32(bar_virt[0]);
	pcie->hb.hb_OutboundCount = 1;
	return 0;
}

/* ---- device tree: the firmware's part ---- */

/*
 * "resets" lists the node's reset lines, each a phandle of a reset
 * controller followed by as many cells as that controller's #reset-cells
 * says; "reset-names" names them in the same order.  Two are used:
 *
 *   "bridge"  a line of the SoC's reset controller that holds the bridge
 *             logic in reset; the cell is the line's number
 *   "rescal"  the calibration block of the SoC's PCIe and SATA PHYs, which
 *             must have run once before any of them works; no cell
 */
static void bcm2712_describe_resets(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	APTR resets = DT_FindProperty(node, (CONST_STRPTR) "resets");
	APTR names = DT_FindProperty(node, (CONST_STRPTR) "reset-names");
	if (resets == NULL || names == NULL)
		return;

	const __be32 *cell = DT_GetPropValue(resets);
	u32 cells_left = DT_GetPropLen(resets) / sizeof(__be32);
	const char *name = DT_GetPropValue(names);
	const char *names_end = name + DT_GetPropLen(names);
	APTR root = DT_OpenKey((CONST_STRPTR) "/");

	for (; cells_left > 0 && name < names_end; name += strlen(name) + 1)
	{
		APTR controller = DT_FindByPHandle(DeviceTreeBase, root, be32(cell[0]));
		u32 args = DT_GetPropertyValueULONG(DeviceTreeBase, controller, "#reset-cells", 0);
		if (controller == NULL || cells_left < 1 + args)
			break;

		if (strcmp(name, "rescal") == 0)
			pcie->soc.rescal = bcm2712_node_registers(DeviceTreeBase, controller);
		else if (strcmp(name, "bridge") == 0 && args == 1)
		{
			u32 line = be32(cell[1]);
			u8 *banks = bcm2712_node_registers(DeviceTreeBase, controller);
			if (banks != NULL)
			{
				pcie->soc.bridge_reset = banks + SW_INIT_BANK(line) * SW_INIT_BANK_SIZE;
				pcie->soc.bridge_reset_bit = SW_INIT_BIT(line);
			}
		}

		cell += 1 + args;
		cells_left -= 1 + args;
	}
	DT_CloseKey(root);
}

/*
 * The register block that switches the slot's power, or NULL: only on the
 * Raspberry Pi 5 board, and only if the pin is what the Pi's bootloader makes
 * of it there, a plain GPIO that drives the supply on.  Anything else is left
 * alone.
 */
static u8 *bcm2712_find_slot_power(APTR DeviceTreeBase)
{
	APTR root = DT_OpenKey((CONST_STRPTR) "/");
	BOOL is_pi5 = DT_IsCompatible(DeviceTreeBase, root, (CONST_STRPTR)PI5_BOARD_COMPATIBLE);
	DT_CloseKey(root);
	if (!is_pi5)
		return NULL;

	/* The span Emu68 maps the RP1's peripherals into; it must hold the bank */
	APTR mmio = DT_OpenKey((CONST_STRPTR)EMU68_MMIO_NODE);
	APTR span_prop = DT_FindProperty(mmio, (CONST_STRPTR)EMU68_MMIO_RP1);
	DT_CloseKey(mmio);
	if (span_prop == NULL || DT_GetPropLen(span_prop) != EMU68_MMIO_CELLS * sizeof(__be32))
		return NULL;

	const __be32 *span = DT_GetPropValue(span_prop);
	if (be32(span[3]) < RP1_SYS_RIO1_END)
		return NULL;
	u8 *io = (u8 *)be32(span[2]) + RP1_IO_BANK1;
	u8 *rio = (u8 *)be32(span[2]) + RP1_SYS_RIO1;

	u32 funcsel = mmio_read32((void *)(io + RP1_IO_CTRL(PI5_SLOT_PWR_EN_PIN))) & RP1_IO_CTRL_FUNCSEL_MASK;
	if (funcsel != RP1_IO_CTRL_FUNCSEL_SYS_RIO || !(mmio_read32((void *)(rio + RP1_RIO_OE)) & PI5_SLOT_PWR_EN) ||
		!(mmio_read32((void *)(rio + RP1_RIO_OUT)) & PI5_SLOT_PWR_EN))
		return NULL;
	return rio;
}

/* Emu68 gives the 68k no RAM above this, and the window must stay below the
 * outbound window and the MSI target in the 32-bit PCI space */
#define BCM2712_DMA_WIN_SIZE 0x80000000ULL

#define PCIE_GEN_MAX 3 /* fastest generation the port can do */
#define PCIE1_DEFAULT_PATH "/axi/pcie@1000110000"

static s32 bcm2712_describe(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	pcie->hb.hb_Name = (CONST_STRPTR) "bcm2712-pcie1";

	/* Only the external port: the alias "pcie1" */
	CONST_STRPTR path = DT_GetAlias(DeviceTreeBase, (CONST_STRPTR) "pcie1");
	APTR pcie1 = DT_OpenKey(path ? path : (CONST_STRPTR)PCIE1_DEFAULT_PATH);
	DT_CloseKey(pcie1);
	if (pcie1 != node)
		return -ENODEV;

	s32 ret = bcm2712_describe_emu68(pcie, DeviceTreeBase);
	if (ret < 0)
		return ret;

	/* One inbound window: the first 2 GiB of RAM, each byte at its own
	 * address.  It is this stack's choice, not the firmware's "dma-ranges",
	 * which puts RAM above 4 GiB in PCI space; see bcm2711.c for why. */
	brcm_window_set_u64(pcie->inbound.pw_BusAddr, 0);
	brcm_window_set_u64(pcie->inbound.pw_CPUAddr, 0);
	brcm_window_set_u64(pcie->inbound.pw_Size, BCM2712_DMA_WIN_SIZE);

	pcie->gen = DT_GetPropertyValueULONG(DeviceTreeBase, node, "max-link-speed", 0);
	if (pcie->gen > PCIE_GEN_MAX)
		pcie->gen = 0;
	pcie->soc.num_lanes = DT_GetPropertyValueULONG(DeviceTreeBase, node, "num-lanes", 0);
	pcie->soc.slot_power = bcm2712_find_slot_power(DeviceTreeBase);

	APTR qos = DT_FindProperty(node, (CONST_STRPTR) "brcm,fifo-qos-map");
	if (qos != NULL && DT_GetPropLen(qos) == sizeof(pcie->soc.qos_map))
	{
		const u8 *map = DT_GetPropValue(qos);

		pcie->soc.has_qos_map = TRUE;
		for (u32 i = 0; i < sizeof(pcie->soc.qos_map); i++)
			pcie->soc.qos_map[i] = map[i];
	}

	/* "interrupts": the first is the bridge's own, the second the MSI line */
	pcie->msi_gic_irq = DT_GetInterrupt(DeviceTreeBase, node, 1);
	for (u32 pin = 1; pin <= 4; pin++)
		pcie->pin_gic_irq[pin - 1] = dt_pci_pin_interrupt(DeviceTreeBase, node, 0, pin);

	bcm2712_describe_resets(pcie, DeviceTreeBase, node);

	Kprintf("[pcie] %s: registers 0x%08lx, window 0x%08lx, generation %ld, MSI interrupt %ld\n", pcie->hb.hb_Name,
			(ULONG)pcie->reg_base, (ULONG)pcie->outbound[0].pw_Virtual, pcie->gen, pcie->msi_gic_irq);
	return 0;
}

/* ---- resets ---- */

/*
 * The bridge's line of the SoC's reset controller: one bit, written to the
 * bank's SET register to assert and to its CLEAR register to release.
 * Linux: brcmstb_reset_assert(), brcmstb_reset_deassert().
 */
static void bcm2712_bridge_reset(struct brcm_pcie *pcie, BOOL assert)
{
	if (pcie->soc.bridge_reset == NULL)
		return;

	mmio_write32(pcie->soc.bridge_reset_bit, (void *)(pcie->soc.bridge_reset + (assert ? SW_INIT_SET : SW_INIT_CLEAR)));
	if (!assert)
		delay_us(&pcie->clock, BRCM_RESET_SETTLE_US); /* the block works some 14 us after release; Linux waits as long as this */
}

/* PERST# is a bit of the bridge's own PCIE_CTRL here, and low is asserted. */
static void bcm2712_perst(struct brcm_pcie *pcie, BOOL assert)
{
	mmio_update32(brcm_reg(pcie, PCIE_MISC_PCIE_CTRL), PCIE_CTRL_PERSTB_MASK, assert ? 0 : PCIE_CTRL_PERSTB_MASK);
}

/*
 * Before the bridge can be reset: release it once, because the calibration
 * block sits in its register file, then run the calibration.
 *
 * The block serves every PCIe PHY of the SoC, the RP1's link included, and its
 * "done" bit is already set when we get here: the Pi's bootloader ran it for
 * the RP1.  It is run again all the same, as the bootloader does when it
 * brings up this port, and as Linux does once at start.  The "done" bit says
 * nothing about this port's PHY.
 * Linux: brcm_pcie_probe() up to reset_control_reset(), and
 * brcm_rescal_reset_set().
 */
static s32 bcm2712_power_on(struct brcm_pcie *pcie)
{
	bcm2712_bridge_reset(pcie, FALSE);

	u8 *rescal = pcie->soc.rescal;
	if (rescal == NULL)
		return 0;

	mmio_set32((void *)(rescal + BRCM_RESCAL_START), BRCM_RESCAL_START_BIT);
	delay_us(&pcie->clock, BRCM_RESCAL_RUN_US); /* the "done" bit of an earlier run may still read as set */
	u32 status = mmio_poll_timeout(&pcie->clock, (void *)(rescal + BRCM_RESCAL_STATUS), BRCM_RESCAL_STATUS_BIT, BRCM_RESCAL_STATUS_BIT,
								   BRCM_RESCAL_TIMEOUT_US);
	mmio_clear32((void *)(rescal + BRCM_RESCAL_START), BRCM_RESCAL_START_BIT);

	if (!(status & BRCM_RESCAL_STATUS_BIT))
	{
		Kprintf("[pcie] %s: the PHY calibration did not finish\n", pcie->hb.hb_Name);
		return -ETIMEDOUT;
	}
	return 0;
}

/* ---- post_setup: after the windows, before the link ---- */

/* One register of the PHY's PLL block and its value for a 54 MHz reference clock */
static const struct
{
	u8 reg;
	u16 value;
} bcm2712_pll_54mhz[] = {
	{0x16, 0x50b9}, {0x17, 0xbda1}, {0x18, 0x0094}, {0x19, 0x97b4}, {0x1b, 0x5030}, {0x1c, 0x5030}, {0x1e, 0x0007},
};

/*
 * The PHY comes out of reset expecting a 100 MHz reference clock; the Pi 5
 * feeds it its 54 MHz crystal.  Without this the PLL does not lock and the
 * link never trains.
 */
static s32 bcm2712_setup_pll(struct brcm_pcie *pcie)
{
	s32 ret = brcm_pcie_mdio_write(pcie, MDIO_PORT0, SET_ADDR_OFFSET, PLL_REGS_ADDR);

	for (u32 i = 0; ret == 0 && i < ARRAY_SIZE(bcm2712_pll_54mhz); i++)
		ret = brcm_pcie_mdio_write(pcie, MDIO_PORT0, bcm2712_pll_54mhz[i].reg, bcm2712_pll_54mhz[i].value);
	if (ret < 0)
	{
		Kprintf("[pcie] %s: the PHY does not answer\n", pcie->hb.hb_Name);
		return ret;
	}

	delay_us(&pcie->clock, PLL_SETTLE_US);

	/* The power-management clock runs from the same reference: tell the port
	 * its period, which times the link's low-power transitions */
	mmio_update32(brcm_reg(pcie, PCIE_RC_PL_PHY_CTL_15), PCIE_RC_PL_PHY_CTL_15_PM_CLK_PERIOD_MASK, PM_CLK_PERIOD_54MHZ);
	return 0;
}

/*
 * Finish the inbound window brcmstb.c programmed (RC_BAR2).
 *
 * In this family every inbound window also has a UBUS remap: the CPU address
 * its start maps to, with an enable bit.  It must be written whole.  The
 * Pi's bootloader leaves its own address there, and enabling the access
 * without replacing that sends every DMA transfer to the bootloader's
 * address instead of the buffer.
 *
 * The other nine windows are switched off, size and remap both: brcmstb.c
 * knows only the three a BCM2711 has, and nothing must stay open from a
 * boot from this port.
 * Linux: set_inbound_win_registers().
 */
static void bcm2712_setup_inbound(struct brcm_pcie *pcie)
{
	u64 cpu = brcm_window_u64(pcie->inbound.pw_CPUAddr);

	for (u32 bar = 1; bar <= BCM2712_NUM_INBOUND_WINS; bar++)
	{
		void *remap = brcm_reg(pcie, PCIE_MISC_UBUS_BAR_CONFIG_REMAP(bar));

		if (bar == BRCM_INBOUND_BAR_IN_USE)
		{
			mmio_write32((u64_lo32(cpu) & UBUS_BAR_CONFIG_REMAP_ADDR_MASK) | UBUS_BAR_CONFIG_REMAP_ACCESS_EN_MASK, remap);
			mmio_write32(u64_hi32(cpu), (u8 *)remap + 4);
			continue;
		}

		mmio_clear32(brcm_reg(pcie, PCIE_MISC_RC_BAR_CONFIG_LO(bar)), RC_BAR_CONFIG_LO_SIZE_MASK);
		mmio_clear32(remap, UBUS_BAR_CONFIG_REMAP_ACCESS_EN_MASK);
	}
}

/*
 * How the bridge behaves towards the SoC's bus when something goes wrong or
 * takes long.
 */
static void bcm2712_setup_ubus(struct brcm_pcie *pcie)
{
	/* A failed access - a device that does not answer - must not become a
	 * bus error on the ARM side: suppress the error replies and read ones */
	mmio_set32(brcm_reg(pcie, PCIE_MISC_UBUS_CTRL),
			   PCIE_MISC_UBUS_CTRL_UBUS_PCIE_REPLY_ERR_DIS_MASK | PCIE_MISC_UBUS_CTRL_UBUS_PCIE_REPLY_DECERR_DIS_MASK);
	mmio_write32(0xffffffff, brcm_reg(pcie, PCIE_MISC_AXI_READ_ERROR_DATA));

	/* A device still starting answers configuration requests with "retry".
	 * Both timeouts end such a request, so both are long: the bus's 250 ms,
	 * the port's own retrying a little less. */
	mmio_write32(UBUS_TIMEOUT_250MS, brcm_reg(pcie, PCIE_MISC_UBUS_TIMEOUT));
	mmio_write32(RC_CONFIG_RETRY_TIMEOUT_240MS, brcm_reg(pcie, PCIE_MISC_RC_CONFIG_RETRY_TIMEOUT));
}

/*
 * Bus priorities of the bridge's traffic towards memory (QoS).  The
 * mechanism that lets a device raise its own priority by vendor messages
 * (VDM) has bugs in this chip; Linux switches it off and sets the fixes the
 * later chip revision (D0) has.  On the earlier one (C1) the fix bit does
 * not stick, and the bridge's outstanding requests are throttled instead.
 */
static void bcm2712_setup_qos(struct brcm_pcie *pcie)
{
	void *axi = brcm_reg(pcie, PCIE_MISC_AXI_INTF_CTRL);

	mmio_update32(axi, AXI_REQFIFO_EN_QOS_PROPAGATION,
				  AXI_EN_RCLK_QOS_ARRAY_FIX | AXI_EN_QOS_UPDATE_TIMING_FIX | AXI_DIS_QOS_GATING_IN_MASTER);
	if (!(mmio_read32(axi) & AXI_EN_QOS_UPDATE_TIMING_FIX))
		mmio_update32(axi, AXI_MASTER_MAX_OUTSTANDING_REQUESTS_MASK, AXI_MAX_OUTSTANDING_THROTTLED);

	mmio_clear32(brcm_reg(pcie, PCIE_MISC_CTRL_1), PCIE_MISC_CTRL_1_EN_VDM_QOS_CONTROL_MASK);

	/* "brcm,fifo-qos-map": the priority for each quarter of queue fill, the
	 * same for every traffic class */
	if (pcie->soc.has_qos_map)
	{
		u32 map = 0;
		for (u32 quarter = 0; quarter < sizeof(pcie->soc.qos_map); quarter++)
			map |= (u32)(pcie->soc.qos_map[quarter] & 0x0f) << (quarter * 4);
		for (u32 tc = 0; tc < PCIE_TRAFFIC_CLASSES; tc++)
			mmio_write32(map, brcm_reg(pcie, PCIE_MISC_TC_QUEUE_TO_QOS_MAP(tc)));
	}
}

/*
 * "num-lanes": the port's reset value for its width can be wrong for the
 * board; the Pi 5 wires one lane.
 * Linux: brcm_pcie_setup().
 */
static void bcm2712_setup_lanes(struct brcm_pcie *pcie)
{
	u32 lanes = pcie->soc.num_lanes;
	void *lnkcap = brcm_reg(pcie, PCIE_RC_CFG_PRIV1_LINK_CAPABILITY);

	if (lanes == 0 || lanes > 4 ||
		mask_extract(mmio_read32(lnkcap), PCIE_RC_CFG_PRIV1_LINK_CAPABILITY_MAX_LINK_WIDTH_MASK) == lanes)
		return;

	mmio_update32(lnkcap, PCIE_RC_CFG_PRIV1_LINK_CAPABILITY_MAX_LINK_WIDTH_MASK,
				  mask_insert(lanes, PCIE_RC_CFG_PRIV1_LINK_CAPABILITY_MAX_LINK_WIDTH_MASK));
	mmio_set32(brcm_reg(pcie, PCIE_RC_PL_REG_PHY_CTL_1), PCIE_RC_PL_REG_PHY_CTL_1_REG_P2_POWERDOWN_ENA_NOSYNC_MASK);
}

/*
 * CLKREQ# is the pin by which a device asks for the reference clock; the
 * port can stop the clock while the pin is high.  An adapter that leaves the
 * pin unconnected then gets no clock, and its device never answers the
 * port's training.  Until the link is up the pin is therefore ignored.
 * Linux: brcm_pcie_start_link().
 */
static void bcm2712_ignore_clkreq(struct brcm_pcie *pcie)
{
	mmio_clear32(brcm_reg(pcie, BCM2712_PCIE_MISC_HARD_DEBUG), HARD_DEBUG_CLKREQ_MASK);
}

static s32 bcm2712_post_setup(struct brcm_pcie *pcie)
{
	s32 ret = bcm2712_setup_pll(pcie);
	if (ret < 0)
		return ret;

	bcm2712_setup_inbound(pcie);
	bcm2712_setup_ubus(pcie);
	bcm2712_setup_qos(pcie);
	bcm2712_setup_lanes(pcie);
	bcm2712_ignore_clkreq(pcie);
	return 0;
}

/* ---- the link ---- */

/*
 * With the link up: drive the reference clock always, whatever CLKREQ# says
 * (the device tree's "safe" brcm,clkreq-mode), and advertise no L1 substates
 * (L1SS), the power states that would need the pin.  This library advertises
 * no link power saving at all, so the modes that keep the pin in play would
 * gain nothing.
 * Linux: brcm_config_clkreq().
 */
static void bcm2712_link_up(struct brcm_pcie *pcie)
{
	mmio_update32(brcm_reg(pcie, BCM2712_PCIE_MISC_HARD_DEBUG), HARD_DEBUG_CLKREQ_MASK,
				  HARD_DEBUG_REFCLK_OVRD_OUT_MASK | HARD_DEBUG_REFCLK_OVRD_ENABLE_MASK);
	mmio_update32(brcm_reg(pcie, PCIE_RC_CFG_PRIV1_ROOT_CAP), PCIE_RC_CFG_PRIV1_ROOT_CAP_L1SS_MODE_MASK,
				  mask_insert(ROOT_CAP_L1SS_MODE_NONE, PCIE_RC_CFG_PRIV1_ROOT_CAP_L1SS_MODE_MASK));
}

/*
 * No link: log the training states the port went through, newest first, and
 * the PCIE_STATUS and HARD_DEBUG registers.  A slot with nothing in it stays
 * in Detect; a device that is there but silent shows Polling.
 */
static void bcm2712_no_link(struct brcm_pcie *pcie)
{
	Kprintf("[pcie] %s: status 0x%08lx, hard debug 0x%08lx, training history:", pcie->hb.hb_Name,
			mmio_read32(brcm_reg(pcie, PCIE_MISC_PCIE_STATUS)), mmio_read32(brcm_reg(pcie, BCM2712_PCIE_MISC_HARD_DEBUG)));
	for (u32 i = 0; i < LTSSM_HIST_WORDS; i++)
		Kprintf(" 0x%08lx", mmio_read32(brcm_reg(pcie, PCIE_RC_PL_LTSSM_HIST(i))));
	Kprintf("\n");
	(void)pcie; /* unused when the build prints nothing */
}

/*
 * Switch the slot's power off and on again, with the device held in reset.
 *
 * Some NVMe drives stop answering when they sit powered with PERST# asserted
 * for long: a WD SN520 trains 15 s after its power came on and no longer 30 s
 * after, whatever the port then does.  The Pi's bootloader switches the slot
 * on at power-on, and AmigaOS gets here later than that.  (A slot the
 * bootloader has probed, because NVMe is in its boot order, never shows this,
 * nor does Linux, which starts the link within seconds.)  A fresh power-on
 * followed at once by the link start cures it.
 */
static BOOL bcm2712_slot_power_cycle(struct brcm_pcie *pcie)
{
	u8 *rio = pcie->soc.slot_power;
	if (rio == NULL)
		return FALSE;

	Kprintf("[pcie] %s: no link, switching the slot's power off and on\n", pcie->hb.hb_Name);
	mmio_write32(PI5_SLOT_PWR_EN, (void *)(rio + RP1_REG_CLR + RP1_RIO_OUT));
	delay_ms(&pcie->clock, SLOT_POWER_OFF_MS);
	mmio_write32(PI5_SLOT_PWR_EN, (void *)(rio + RP1_REG_SET + RP1_RIO_OUT));
	delay_ms(&pcie->clock, SLOT_POWER_ON_MS);
	return TRUE;
}

const struct brcm_pcie_cfg brcm_pcie_soc = {
	.hard_debug = BCM2712_PCIE_MISC_HARD_DEBUG,
	.max_burst = BURST_SIZE_512,
	.quirks = BRCM_QUIRK_NO_SSC | BRCM_QUIRK_EMPTY_SLOT_OK | BRCM_QUIRK_KEEP_BRIDGE | BRCM_QUIRK_NO_SCB_SIZE |
			  BRCM_QUIRK_L23_ON_DETACH | BRCM_QUIRK_PERST_IN_BRIDGE,
	.describe = bcm2712_describe,
	.power_on = bcm2712_power_on,
	.bridge_reset = bcm2712_bridge_reset,
	.perst = bcm2712_perst,
	.post_setup = bcm2712_post_setup,
	.link_up = bcm2712_link_up,
	.slot_power_cycle = bcm2712_slot_power_cycle,
	.no_link = bcm2712_no_link,
};
