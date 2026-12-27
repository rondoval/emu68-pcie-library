// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm2712-pcie.hostbridge: the external PCIe port of the BCM2712 (Raspberry
 * Pi 5), the one on the board's FPC connector.
 *
 * The BCM2712 has three such bridges, and Emu68 leaves this one (pcie1) to
 * the 68k.  pcie2 carries the RP1, which Emu68 itself runs on: its node is
 * "reserved", so pcie.library never passes it to this module.
 *
 * Every address comes from devicetree.resource 2.0.  An Emu68 without that, or
 * without 68k addresses in its tree, is refused.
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

#include <exec/libraries.h>

#include <brcmstb.h>
#include <bcm2712_regs.h>
#include <bits.h>
#include <debug.h>
#include <devtree.h>
#include <errors.h>
#include <iomem.h>
#include <pci_dt.h>
#include <strutil.h>
#include <timing.h>

static inline void *brcm_reg(const struct brcm_pcie *pcie, u32 offset)
{
	return pcie->reg_base + offset;
}

/* ---- device tree: addresses and windows ---- */

/**
 * bcm2712_registers() - Find the registers of a node.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The node, or NULL.
 *
 * Return: their 68k address, or NULL.
 */
static u8 *bcm2712_registers(APTR DeviceTreeBase, APTR node)
{
	APTR address = NULL;

	if (node == NULL || DT_GetRegAddress(node, 0, &address, NULL) != DTERR_OK)
		return NULL;
	return address;
}

/**
 * bcm2712_find_ram() - Find the RAM in the inbound window; see brcm_find_ram_fn.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @window_size: The size of the inbound window, which starts at CPU address 0.
 * @ram: Receives the 68k addresses of the RAM, and the offset to its CPU addresses.
 *
 * Return: TRUE; FALSE if no range has the RAM at CPU addresses that begin in the window.
 */
static BOOL bcm2712_find_ram(APTR DeviceTreeBase, APTR node, u64 window_size, struct dt_dma_window *ram)
{
	APTR memory = DT_OpenKey((CONST_STRPTR) "/memory");
	const u32 address = (u32)bcm2712_registers(DeviceTreeBase, memory);
	DT_CloseKey(memory);

	struct DTDMARange range;
	for (u32 index = 0; address != 0 && DT_GetDMARange(node, index, &range) == DTERR_OK; index++)
	{
		const u64 offset = ((u64)range.offsetHigh << 32) | range.offsetLow;

		if (address >= range.start && address < range.end && range.start + offset < window_size)
		{
			*ram = (struct dt_dma_window){.start = range.start, .end = range.end, .offset = offset};
			return TRUE;
		}
	}
	return FALSE;
}

/**
 * bcm2712_outbound() - Find an outbound window's 68k address; see brcm_translate_fn.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @range: The window's record of "ranges".
 *
 * Return: the 68k address; NULL when the 68k does not reach all of the window.
 */
static u8 *bcm2712_outbound(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range)
{
	APTR address = NULL;

	if (u64_hi32(range->size) != 0 ||
		DT_GetBusAddress(node, u64_hi32(range->bus), u64_lo32(range->bus), u64_lo32(range->size), &address) != DTERR_OK)
		return NULL;
	return address;
}

/**
 * bcm2712_describe_windows() - Read the bridge's windows.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 *
 * Return: 0, or -EINVAL without a window in each direction.
 */
static s32 bcm2712_describe_windows(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	struct dt_pci_ranges it;
	struct dt_pci_range dma; /* the first record: the RAM */
	s32 ret = -EINVAL;

	if (dt_pci_ranges_open(DeviceTreeBase, node, "dma-ranges", &it) && dt_pci_ranges_next(&it, &dma))
		ret = brcm_pcie_set_inbound(pcie, DeviceTreeBase, node, &dma, bcm2712_find_ram);
	if (ret < 0)
	{
		Kprintf("[pcie] %s: dma-ranges gives no usable window\n", pcie->hb.hb_Name);
		return ret;
	}
	brcm_pcie_describe_message_window(pcie, DeviceTreeBase, node);
	return brcm_pcie_describe_outbound(pcie, DeviceTreeBase, node, bcm2712_outbound);
}

/* ---- device tree: resets, and the slot's power ---- */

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

	for (; cells_left > 0 && name < names_end; name += strlen(name) + 1)
	{
		APTR controller = DT_FindKeyByPHandle(be32(cell[0]));
		u32 args = DT_GetPropertyValueULONG(DeviceTreeBase, controller, "#reset-cells", 0);
		if (controller == NULL || cells_left < 1 + args)
			break;

		if (strcmp(name, "rescal") == 0)
			pcie->soc.rescal = bcm2712_registers(DeviceTreeBase, controller);
		else if (strcmp(name, "bridge") == 0 && args == 1)
		{
			u32 line = be32(cell[1]);
			u8 *banks = bcm2712_registers(DeviceTreeBase, controller);
			if (banks != NULL)
			{
				pcie->soc.bridge_reset = banks + SW_INIT_BANK(line) * SW_INIT_BANK_SIZE;
				pcie->soc.bridge_reset_bit = SW_INIT_BIT(line);
			}
		}

		cell += 1 + args;
		cells_left -= 1 + args;
	}
}

/**
 * bcm2712_find_slot_power() - Find what switches the slot's power.
 * @DeviceTreeBase: devicetree.resource.
 *
 * Only on the Raspberry Pi 5 board, only if nothing else has the pin, and only
 * if the pin is what the Pi's bootloader makes of it there: a plain GPIO that
 * drives the supply on.  Anything else is left alone.
 *
 * Return: the register block that drives the pins of its bank, or NULL.
 */
static u8 *bcm2712_find_slot_power(APTR DeviceTreeBase)
{
	APTR root = DT_OpenKey((CONST_STRPTR) "/");
	const BOOL is_pi5 = DT_IsKeyCompatible(root, (CONST_STRPTR)PI5_BOARD_COMPATIBLE) != 0;
	DT_CloseKey(root);

	APTR gpio = is_pi5 ? DT_FindKeyByCompatible(NULL, (CONST_STRPTR)RP1_GPIO_COMPATIBLE) : NULL;
	if (gpio == NULL || !DT_IsPinFree(DeviceTreeBase, gpio, PI5_SLOT_PWR_EN_GPIO))
		return NULL;

	APTR io = NULL;
	APTR rio = NULL;
	ULONG io_size = 0;
	ULONG rio_size = 0;
	if (DT_GetRegAddress(gpio, RP1_GPIO_REG_IO_BANK, &io, &io_size) != DTERR_OK || io_size < 2 * RP1_GPIO_BANK_SIZE ||
		DT_GetRegAddress(gpio, RP1_GPIO_REG_SYS_RIO, &rio, &rio_size) != DTERR_OK || rio_size < 2 * RP1_GPIO_BANK_SIZE)
		return NULL;

	u8 *io_bank1 = (u8 *)io + RP1_GPIO_BANK_SIZE;
	u8 *rio_bank1 = (u8 *)rio + RP1_GPIO_BANK_SIZE;
	const u32 funcsel = mmio_read32((void *)(io_bank1 + RP1_IO_CTRL(PI5_SLOT_PWR_EN_PIN))) & RP1_IO_CTRL_FUNCSEL_MASK;
	if (funcsel != RP1_IO_CTRL_FUNCSEL_SYS_RIO || !(mmio_read32((void *)(rio_bank1 + RP1_RIO_OE)) & PI5_SLOT_PWR_EN) ||
		!(mmio_read32((void *)(rio_bank1 + RP1_RIO_OUT)) & PI5_SLOT_PWR_EN))
		return NULL;
	return rio_bank1;
}

/* ---- device tree: the bridge ---- */

#define DEVICETREE_CALLS_VERSION 2 /* devicetree.resource has the calls used here from this version on */
#define PCIE_GEN_MAX 3 /* fastest generation the port can do */

/**
 * bcm2712_describe() - Read the bridge's node; see struct brcm_pcie_cfg.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 *
 * Return: 0; -ENODEV on an Emu68 whose tree has no 68k addresses for the port; -EINVAL when the node lacks
 * something the bridge needs.
 */
static s32 bcm2712_describe(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	pcie->hb.hb_Name = (CONST_STRPTR) "bcm2712-pcie1";

	if (((const struct Library *)DeviceTreeBase)->lib_Version < DEVICETREE_CALLS_VERSION)
	{
		Kprintf("[pcie] %s: this Emu68 is too old: devicetree.resource is version %ld, not %ld\n", pcie->hb.hb_Name,
				(LONG)((const struct Library *)DeviceTreeBase)->lib_Version, (LONG)DEVICETREE_CALLS_VERSION);
		return -ENODEV;
	}

	pcie->reg_base = bcm2712_registers(DeviceTreeBase, node);
	if (pcie->reg_base == NULL)
	{
		Kprintf("[pcie] %s: the tree gives no 68k address for the port's registers\n", pcie->hb.hb_Name);
		return -ENODEV;
	}

	s32 ret = bcm2712_describe_windows(pcie, DeviceTreeBase, node);
	if (ret < 0)
		return ret;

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

	bcm2712_describe_resets(pcie, DeviceTreeBase, node);

	Kprintf("[pcie] %s: registers 0x%08lx, window 0x%08lx, generation %ld\n", pcie->hb.hb_Name,
			(ULONG)pcie->reg_base, (ULONG)pcie->outbound[0].pw_Virtual, pcie->gen);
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
 * Set the UBUS remap of inbound window @bar: the CPU address that the start of
 * the window maps to, and the bit that enables the access.
 *
 * Every inbound window of this bridge has such a register pair.  Both registers
 * must be written completely.  The Pi's bootloader leaves its own address in
 * them, and setting only the enable bit would send every DMA transfer to that
 * address instead of the buffer.
 */
static void bcm2712_set_remap(struct brcm_pcie *pcie, u32 bar, u64 cpu)
{
	u8 *remap = brcm_reg(pcie, PCIE_MISC_UBUS_BAR_CONFIG_REMAP(bar));

	mmio_write32((u64_lo32(cpu) & UBUS_BAR_CONFIG_REMAP_ADDR_MASK) | UBUS_BAR_CONFIG_REMAP_ACCESS_EN_MASK, remap);
	mmio_write32(u64_hi32(cpu), remap + 4);
}

/*
 * Program the inbound window to the interrupt controller that receives the
 * messages (hb_MsgBlock).  A device's write to the window's PCI address then
 * reaches that controller's registers.
 */
static void bcm2712_setup_message_window(struct brcm_pcie *pcie)
{
	const u64 bus = brcm_window_u64(pcie->message.pw_BusAddr);
	const u64 cpu = brcm_window_u64(pcie->message.pw_CPUAddr);
	const u32 size = brcm_pcie_encode_ibar_size(brcm_window_u64(pcie->message.pw_Size));
	u8 *config = brcm_reg(pcie, PCIE_MISC_RC_BAR_CONFIG_LO(BCM2712_MESSAGE_BAR));

	mmio_write32((u64_lo32(bus) & ~(u32)RC_BAR_CONFIG_LO_SIZE_MASK) | size, config);
	mmio_write32(u64_hi32(bus), config + 4);
	bcm2712_set_remap(pcie, BCM2712_MESSAGE_BAR, cpu);
	Kprintf("[pcie] %s: writes to PCI address 0x%lx%08lx are forwarded to 0x%lx%08lx for message interrupts\n",
			pcie->hb.hb_Name, u64_hi32(bus), u64_lo32(bus), u64_hi32(cpu), u64_lo32(cpu));
}

/*
 * Set up all inbound windows.  brcmstb.c has programmed the one for the RAM
 * (RC_BAR2), which only needs its remap.  The message window is programmed if
 * the device tree has one.
 *
 * All others are disabled, with both their size and their remap: brcmstb.c
 * handles only the three windows a BCM2711 has, and the bootloader may have
 * used more of them to boot from this port.
 * Linux: set_inbound_win_registers().
 */
static void bcm2712_setup_inbound(struct brcm_pcie *pcie)
{
	for (u32 bar = 1; bar <= BCM2712_NUM_INBOUND_WINS; bar++)
	{
		if (bar == BRCM_INBOUND_BAR_IN_USE)
			bcm2712_set_remap(pcie, bar, brcm_window_u64(pcie->inbound.pw_CPUAddr));
		else if (bar == BCM2712_MESSAGE_BAR && pcie->hb.hb_MsgBlock != NULL)
			bcm2712_setup_message_window(pcie);
		else
		{
			mmio_clear32(brcm_reg(pcie, PCIE_MISC_RC_BAR_CONFIG_LO(bar)), RC_BAR_CONFIG_LO_SIZE_MASK);
			mmio_clear32(brcm_reg(pcie, PCIE_MISC_UBUS_BAR_CONFIG_REMAP(bar)), UBUS_BAR_CONFIG_REMAP_ACCESS_EN_MASK);
		}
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
