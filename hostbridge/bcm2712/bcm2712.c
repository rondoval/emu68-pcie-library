// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm2712-pcie.hostbridge: the external PCIe port of the BCM2712 (Raspberry
 * Pi 5), the one on the board's FPC connector.
 *
 * The BCM2712 has three such bridges, and Emu68 leaves this one (pcie1) to
 * the 68k.  pcie2 carries the RP1, which Emu68 itself runs on.  This module must
 * never touch it: the PiStorm's bus would stop.
 *
 *   with "guest-ranges" (CDT_HasGuestRanges())  the node of pcie2 is "reserved",
 *       so pcie.library does not pass it to this module, and the tree has 68k
 *       addresses.
 *   without it, as on Emu68 26.0  nothing marks pcie2, and pcie.library offers it
 *       like pcie1.  /emu68/bcm2712-pcie1 describes the port that is for drivers:
 *       bcm2712_describe_port_legacy() takes that one and no other.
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
#include <byteorder.h>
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

/* The node in which an Emu68 without "guest-ranges" describes the port.  Each
 * property has two cells:
 *
 *     "reg"       the 68k address of the registers, and their size
 *     "bar-virt"  the 68k address of the one outbound window Emu68 maps, and its size
 *     "bar-phys"  the window's CPU address, high half first
 *     "bar-bus"   its PCI address, high half first
 *
 * The bridge's own "ranges" are the firmware's there, with larger windows at other
 * addresses. */
#define BCM2712_LEGACY_PORT "/emu68/bcm2712-pcie1"

/**
 * bcm2712_read_pair() - Read a property of two cells.
 * @DeviceTreeBase: devicetree.resource.
 * @key: The node.
 * @name: The property.
 * @first: Receives the first cell.
 * @second: Receives the second one.
 *
 * Return: TRUE; FALSE if the node has no such property of that length.
 */
static BOOL bcm2712_read_pair(APTR DeviceTreeBase, APTR key, const char *name, u32 *first, u32 *second)
{
	APTR property = DT_FindProperty(key, (CONST_STRPTR)name);
	if (property == NULL || DT_GetPropLen(property) != 2 * sizeof(__be32))
		return FALSE;

	const __be32 *cells = DT_GetPropValue(property);
	*first = be32(cells[0]);
	*second = be32(cells[1]);
	return TRUE;
}

/**
 * bcm2712_describe_port_legacy() - Check that the bridge is for drivers, and take its outbound window.
 * @pcie: The bridge, with its registers set.
 * @DeviceTreeBase: devicetree.resource, whose tree has no "guest-ranges".
 *
 * Return: 0; -ENODEV if Emu68 does not say that this bridge is for drivers.
 */
static s32 bcm2712_describe_port_legacy(struct brcm_pcie *pcie, APTR DeviceTreeBase)
{
	APTR port = DT_OpenKey((CONST_STRPTR)BCM2712_LEGACY_PORT);
	if (port == NULL)
		return -ENODEV;

	u32 block, block_size, window, window_size, cpu_high, cpu_low, bus_high, bus_low;
	const BOOL complete = bcm2712_read_pair(DeviceTreeBase, port, "reg", &block, &block_size) &&
						  bcm2712_read_pair(DeviceTreeBase, port, "bar-virt", &window, &window_size) &&
						  bcm2712_read_pair(DeviceTreeBase, port, "bar-phys", &cpu_high, &cpu_low) &&
						  bcm2712_read_pair(DeviceTreeBase, port, "bar-bus", &bus_high, &bus_low);
	DT_CloseKey(port);

	if (!complete || block != (u32)pcie->reg_base || window == 0 || window_size == 0)
		return -ENODEV;

	struct PCIWindow *outbound = &pcie->outbound[0];
	brcm_window_set(outbound, (u64)bus_high << 32 | bus_low, (u64)cpu_high << 32 | cpu_low, window_size);
	outbound->pw_Flags = 0;
	outbound->pw_Virtual = (APTR)window;
	pcie->hb.hb_OutboundCount = 1;
	return 0;
}

/**
 * bcm2712_describe_windows() - Read the bridge's windows.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @guest: Whether the tree has "guest-ranges".
 *
 * Return: 0; -ENODEV if the bridge is not for drivers; -EINVAL without a window in each direction.
 */
static s32 bcm2712_describe_windows(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, BOOL guest)
{
	struct dt_pci_ranges it;
	struct dt_pci_range dma; /* the first record: the RAM */
	s32 ret = guest ? brcm_pcie_describe_outbound(pcie, DeviceTreeBase, node, brcm_pcie_translate)
					: bcm2712_describe_port_legacy(pcie, DeviceTreeBase);
	if (ret < 0)
		return ret;

	ret = -EINVAL;
	if (dt_pci_ranges_open(DeviceTreeBase, node, "dma-ranges", &it) && dt_pci_ranges_next(&it, &dma))
		ret = guest ? brcm_pcie_set_inbound(pcie, DeviceTreeBase, node, &dma) : brcm_pcie_set_inbound_legacy(pcie, &dma);
	if (ret < 0)
	{
		Kprintf("[pcie] %s: dma-ranges gives no usable window\n", pcie->hb.hb_Name);
		return ret;
	}
	brcm_pcie_describe_message_window(pcie, DeviceTreeBase, node);
	return 0;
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
	APTR names = DT_FindProperty(node, (CONST_STRPTR) "reset-names");
	if (names == NULL)
		return;

	const char *name = DT_GetPropValue(names);
	const char *names_end = name + DT_GetPropLen(names);
	struct dt_reference reset;

	for (u32 index = 0; name < names_end; index++, name += strlen(name) + 1)
	{
		if (!CDT_GetReference(DeviceTreeBase, node, "resets", "#reset-cells", index, &reset))
			continue;

		if (strcmp(name, "rescal") == 0)
			pcie->soc.rescal = CDT_GetRegAddress(DeviceTreeBase, reset.key, 0);
		else if (strcmp(name, "bridge") == 0 && reset.cells == 1)
		{
			const u32 line = be32(reset.args[0]);
			u8 *banks = CDT_GetRegAddress(DeviceTreeBase, reset.key, 0);
			if (banks != NULL)
			{
				pcie->soc.bridge_reset = banks + SW_INIT_BANK(line) * SW_INIT_BANK_SIZE;
				pcie->soc.bridge_reset_bit = SW_INIT_BIT(line);
			}
		}
	}
}

/**
 * bcm2712_find_slot_power() - Find what switches the slot's power.
 * @DeviceTreeBase: devicetree.resource.
 *
 * Only on a Raspberry Pi 5 or a Compute Module 5 (not tested there), only if
 * nothing else has the pin, and only if the pin is what the Pi's bootloader
 * makes of it on a Pi 5: a plain GPIO that drives the supply on.  Anything else
 * is left alone.
 *
 * Return: the register block that drives the pins of its bank, or NULL.
 */
static u8 *bcm2712_find_slot_power(APTR DeviceTreeBase)
{
	APTR root = DT_OpenKey((CONST_STRPTR) "/");
	const BOOL known_board = CDT_IsCompatible(DeviceTreeBase, root, (CONST_STRPTR)PI5_BOARD_COMPATIBLE) ||
							 CDT_IsCompatible(DeviceTreeBase, root, (CONST_STRPTR)CM5_BOARD_COMPATIBLE);
	DT_CloseKey(root);

	APTR gpio = known_board ? CDT_FindKeyByCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP1_GPIO_COMPATIBLE, DT_STATUS_OKAY)
							: NULL;
	if (gpio == NULL || !CDT_IsPinFree(DeviceTreeBase, gpio, PI5_SLOT_PWR_EN_GPIO))
		return NULL;

	u8 *io = CDT_GetRegAddress(DeviceTreeBase, gpio, RP1_GPIO_REG_IO_BANK);
	u8 *rio = CDT_GetRegAddress(DeviceTreeBase, gpio, RP1_GPIO_REG_SYS_RIO);
	if (io == NULL || rio == NULL)
		return NULL;

	u8 *io_bank1 = io + RP1_GPIO_BANK_SIZE;
	u8 *rio_bank1 = rio + RP1_GPIO_BANK_SIZE;
	const u32 funcsel = mmio_read32((void *)(io_bank1 + RP1_IO_CTRL(PI5_SLOT_PWR_EN_PIN))) & RP1_IO_CTRL_FUNCSEL_MASK;
	if (funcsel != RP1_IO_CTRL_FUNCSEL_SYS_RIO || !(mmio_read32((void *)(rio_bank1 + RP1_RIO_OE)) & PI5_SLOT_PWR_EN) ||
		!(mmio_read32((void *)(rio_bank1 + RP1_RIO_OUT)) & PI5_SLOT_PWR_EN))
		return NULL;
	return rio_bank1;
}

/* ---- device tree: the bridge ---- */

#define PCIE_GEN_MAX 3 /* fastest generation the port can do */

/**
 * bcm2712_describe() - Read the bridge's node; see struct brcm_pcie_cfg.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 *
 * Return: 0; -ENODEV for a bridge that Emu68 does not leave to drivers, or whose registers the 68k does not
 * reach; -EINVAL when the node lacks something the bridge needs.
 */
static s32 bcm2712_describe(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	pcie->hb.hb_Name = (CONST_STRPTR) "bcm2712-pcie1";

	pcie->reg_base = CDT_GetRegAddress(DeviceTreeBase, node, 0);
	if (pcie->reg_base == NULL)
	{
		Kprintf("[pcie] %s: the tree gives no 68k address for the port's registers\n", pcie->hb.hb_Name);
		return -ENODEV;
	}

	s32 ret = bcm2712_describe_windows(pcie, DeviceTreeBase, node, CDT_HasGuestRanges(DeviceTreeBase));
	if (ret < 0)
	{
		if (ret == -ENODEV)
			Kprintf("[pcie] %s: %s is not for drivers on this Emu68\n", pcie->hb.hb_Name, DT_GetKeyName(node));
		return ret;
	}

	pcie->gen = CDT_GetPropULONG(DeviceTreeBase, node, "max-link-speed", 0);
	if (pcie->gen > PCIE_GEN_MAX)
		pcie->gen = 0;
	pcie->soc.num_lanes = CDT_GetPropULONG(DeviceTreeBase, node, "num-lanes", 0);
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
