// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm2711-pcie.hostbridge: the PCIe host bridge of the BCM2711 (Raspberry
 * Pi 4, Pi 400, Compute Module 4).
 *
 * The port has one lane.  On a Pi 4 it ends at the soldered VL805 USB
 * controller; on a CM4 carrier it is the board's slot or M.2 socket.
 *
 * This file is what the BCM2711 does its own way; the bring-up is in
 * brcmstb.c.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#include <clib/devicetree_protos.h>
#include <clib/mailbox_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <proto/exec.h>
#include <proto/devicetree.h>
#include <proto/mailbox.h>
#endif

#include <brcmstb.h>
#include <pci_dt.h>
#include <bits.h>
#include <debug.h>
#include <devtree.h>
#include <errors.h>
#include <iomem.h>
#include <timing.h>

/* ---- device tree ---- */

/*
 * Both kinds of window come from the bridge's node, "ranges" the outbound ones
 * and "dma-ranges" the inbound one.  What the two properties are worth depends
 * on the Emu68:
 *
 *   with "guest-ranges" (DT_HasGuestRanges())  they are what Emu68 wants the
 *       bridge to do, and the buses above the bridge lead to 68k addresses:
 *       brcmstb_windows.c, shared with the BCM2712
 *   without it  they are the firmware's, and the two *_legacy() functions fill
 *       in what is missing.  They go when no supported Emu68 lacks the flag.
 */

/* The end of the inbound window without "guest-ranges" */
#define BCM2711_DMA_WIN_END 0x80000000ULL /* CPU address the window stops at */

/**
 * bcm2711_inbound_legacy() - Choose the inbound window where the tree states the firmware's.
 * @pcie: The bridge; its inbound window is set.
 * @dma: The first record of "dma-ranges".
 *
 * "dma-ranges" says two things: which CPU memory a device may reach, and at
 * which PCI address the firmware would have it appear.  Only the first is
 * taken from it.
 *
 * Where the window sits in PCI space is the host's choice - RC_BAR2 takes a
 * base address, and the memory behind it starts at CPU address 0 either way.
 * CM4 firmware chooses a base above 4 GiB (0x4_0000_0000), which would make
 * every DMA address a 64-bit "CPU address + 16 GiB".  Drivers from before
 * PRM_DMAOffset hand a device the 68k address unchanged, so the window is
 * placed at base 0 instead: same memory, bus address == CPU address, which on
 * these Emu68 builds is the 68k address.
 *
 * The window also stops at 2 GiB.  Emu68 gives the 68k side no RAM beyond
 * that, and it keeps the window below the outbound window and the MSI
 * target, which share the 32-bit PCI space with it.
 *
 * Return: 0, or -EINVAL when the record leaves no window.
 */
static s32 bcm2711_inbound_legacy(struct brcm_pcie *pcie, const struct dt_pci_range *dma)
{
	if (dma->size == 0 || dma->cpu >= BCM2711_DMA_WIN_END)
		return -EINVAL;

	u64 size = dma->size;
	if (size > BCM2711_DMA_WIN_END - dma->cpu)
		size = BCM2711_DMA_WIN_END - dma->cpu;

	brcm_window_set_u64(pcie->inbound.pw_BusAddr, dma->cpu);
	brcm_window_set_u64(pcie->inbound.pw_CPUAddr, dma->cpu);
	brcm_window_set_u64(pcie->inbound.pw_Size, size);
	pcie->inbound.pw_Virtual = (APTR)(ULONG)dma->cpu;
	return 0;
}

/**
 * bcm2711_find_ram() - Find the RAM in the inbound window, as the bus above the bridge has it.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @window_size: The size of the inbound window, which starts at CPU address 0.
 * @ram: Receives the 68k addresses of the RAM, and the offset to its CPU addresses.
 *
 * The bus can have several ranges of 68k addresses. The one with the first byte of /memory is the RAM.
 *
 * Return: TRUE; FALSE if no range has the RAM at CPU addresses that begin in the window.
 */
static BOOL bcm2711_find_ram(APTR DeviceTreeBase, APTR node, u64 window_size, struct dt_dma_window *ram)
{
	APTR memory = DT_OpenKey((CONST_STRPTR) "/memory");
	const u32 address = (u32)DT_GetBaseAddressVirtual(DeviceTreeBase, memory, 0);
	DT_CloseKey(memory);

	if (address == 0)
		return FALSE;
	for (u32 index = 0; DT_GetDmaWindow(DeviceTreeBase, node, index, ram); index++)
	{
		if (address >= ram->start && address < ram->end && ram->start + ram->offset < window_size)
			return TRUE;
	}
	return FALSE;
}

/**
 * bcm2711_describe_inbound() - Read the inbound (DMA) window.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @guest: Whether the tree has "guest-ranges".
 *
 * Return: 0, or -EINVAL without a usable window.
 */
static s32 bcm2711_describe_inbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, BOOL guest)
{
	struct dt_pci_ranges it;
	struct dt_pci_range dma; /* the first record only: the bridge gets one window */
	s32 ret = -EINVAL;

	if (dt_pci_ranges_open(DeviceTreeBase, node, "dma-ranges", &it) && dt_pci_ranges_next(&it, &dma))
		ret = guest ? brcm_pcie_set_inbound(pcie, DeviceTreeBase, node, &dma, bcm2711_find_ram)
					: bcm2711_inbound_legacy(pcie, &dma);
	if (ret < 0)
		Kprintf("[pcie] %s: dma-ranges gives no usable window\n", pcie->hb.hb_Name);
	return ret;
}

/**
 * bcm2711_outbound_legacy() - Find an outbound window's 68k address without "guest-ranges".
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @range: The window's record of "ranges".
 *
 * The CPU side of a window lies above 4 GiB (0x6_0000_0000 on the Pi 4), and
 * the buses above the bridge do not say where the 68k sees it.  These Emu68
 * builds say it in three properties they add to the node: emu68,pci-mmio-phys,
 * -virt and -size, the one span they map.
 *
 * Return: the 68k address; NULL for a window outside the span, or when this
 * Emu68 maps none.
 */
static u8 *bcm2711_outbound_legacy(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range)
{
	APTR phys_prop = DT_FindProperty(node, (CONST_STRPTR) "emu68,pci-mmio-phys");
	if (phys_prop == NULL)
	{
		Kprintf("[pcie] %s: no emu68,pci-mmio-phys: this Emu68 does not map the PCI windows\n", DT_GetKeyName(node));
		return NULL;
	}
	const u64 mmio_phys = DT_GetNumber(DT_GetPropValue(phys_prop), DT_GetPropLen(phys_prop) / sizeof(__be32));
	u8 *mmio_virt = (u8 *)DT_GetPropertyValueULONG(DeviceTreeBase, node, "emu68,pci-mmio-virt", 0);
	const u64 mmio_size = DT_GetPropertyValueULONG(DeviceTreeBase, node, "emu68,pci-mmio-size", SZ_64M);

	if (range->cpu < mmio_phys || range->cpu + range->size > mmio_phys + mmio_size)
		return NULL;
	return mmio_virt + (ULONG)(range->cpu - mmio_phys);
}

/**
 * bcm2711_outbound_guest() - Find an outbound window's 68k address with "guest-ranges".
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @range: The window's record of "ranges".
 *
 * Return: the 68k address; NULL when the 68k does not reach all of the window.
 */
static u8 *bcm2711_outbound_guest(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range)
{
	return DT_GetBusAddressVirtual(DeviceTreeBase, node, range->bus, range->size);
}

/**
 * bcm2711_describe() - Read the bridge's node; see struct brcm_pcie_cfg.
 * @pcie: The bridge.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 *
 * Return: 0, or -EINVAL when the node lacks something the bridge needs.
 */
static s32 bcm2711_describe(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	pcie->hb.hb_Name = (CONST_STRPTR) "bcm2711-pcie";

	pcie->reg_base = DT_GetBaseAddressVirtual(DeviceTreeBase, node, 0);
	if (pcie->reg_base == NULL)
	{
		Kprintf("[pcie] %s: the node has no register address\n", pcie->hb.hb_Name);
		return -EINVAL;
	}

	pcie->ssc = DT_FindProperty(node, (CONST_STRPTR) "brcm,enable-ssc") != NULL;
	pcie->gen = 0; /* whatever the two ends agree on */

	brcm_pcie_describe_interrupts(pcie, DeviceTreeBase, node);

	const BOOL guest = DT_HasGuestRanges(DeviceTreeBase);
	s32 ret = bcm2711_describe_inbound(pcie, DeviceTreeBase, node, guest);
	if (ret == 0)
		ret = brcm_pcie_describe_outbound(pcie, DeviceTreeBase, node, guest ? bcm2711_outbound_guest : bcm2711_outbound_legacy);
	return ret;
}

/* ---- resets: two bits of one register ---- */

static void bcm2711_bridge_reset(struct brcm_pcie *pcie, BOOL assert)
{
	mmio_update32((void *)(pcie->reg_base + PCIE_RGR1_SW_INIT_1), PCIE_RGR1_SW_INIT_1_INIT_MASK,
				  assert ? PCIE_RGR1_SW_INIT_1_INIT_MASK : 0);
}

static void bcm2711_perst(struct brcm_pcie *pcie, BOOL assert)
{
	mmio_update32((void *)(pcie->reg_base + PCIE_RGR1_SW_INIT_1), PCIE_RGR1_SW_INIT_1_PERST_MASK,
				  assert ? PCIE_RGR1_SW_INIT_1_PERST_MASK : 0);
}

/* ---- the Pi 4's VL805 ---- */

#define MAILBOX_PROP_REQ_CODE 0x00000000UL
#define MAILBOX_PROP_RESP_CODE_SUCCESS 0x80000000UL
#define MAILBOX_TAG_NOTIFY_XHCI_RESET 0x00030058UL
#define VL805_PCI_ADDRESS 0x100000 /* bus 1, device 0, function 0, as the tag wants it */
#define VL805_FIRMWARE_SETTLE_US 1200 /* what 2.8 waited before the first access */

/*
 * The Pi 4's USB controller, a VIA VL805 behind this bridge, keeps its
 * firmware in RAM and loses it with every reset of the link.  The VideoCore
 * firmware holds a copy and loads it when asked through its mailbox.  It
 * finds the chip by its PCI address, so the bus must be enumerated first; a
 * board without a VL805 (a CM4) answers the request and does nothing.
 */
static void bcm2711_bus_ready(struct brcm_pcie *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;
	APTR MailboxBase = OpenResource((CONST_STRPTR) "mailbox.resource");
	if (!MailboxBase)
	{
		Kprintf("[pcie] %s: no mailbox.resource: a VL805 stays without firmware\n", pcie->hb.hb_Name);
		return;
	}

	ULONG command[] = {
		0,							   /* buffer size, set below */
		MAILBOX_PROP_REQ_CODE,		   /* request */
		MAILBOX_TAG_NOTIFY_XHCI_RESET, /* tag */
		sizeof(u32),				   /* value buffer size */
		sizeof(u32),				   /* value length */
		VL805_PCI_ADDRESS,
		0, /* end tag */
	};
	command[0] = sizeof(command);

	MB_RawCommand(command);
	if (command[0] == 0xffffffff || command[1] != MAILBOX_PROP_RESP_CODE_SUCCESS)
	{
		Kprintf("[pcie] %s: VL805 firmware load failed, code=0x%08lx\n", pcie->hb.hb_Name, command[1]);
		return;
	}

	delay_us(&pcie->clock, VL805_FIRMWARE_SETTLE_US);
}

const struct brcm_pcie_cfg brcm_pcie_soc = {
	.hard_debug = PCIE_MISC_HARD_PCIE_HARD_DEBUG,
	.max_burst = BURST_SIZE_128,
	.quirks = 0,
	.describe = bcm2711_describe,
	.bridge_reset = bcm2711_bridge_reset,
	.perst = bcm2711_perst,
	.bus_ready = bcm2711_bus_ready,
};
