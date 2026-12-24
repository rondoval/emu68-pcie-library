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
 * The inbound (DMA) window.
 *
 * "dma-ranges" says two things: which CPU memory a device may reach, and at
 * which PCI address the firmware would have it appear.  Only the first is
 * taken from it.
 *
 * Where the window sits in PCI space is the host's choice - RC_BAR2 takes a
 * base address, and the memory behind it starts at CPU address 0 either way.
 * CM4 firmware chooses a base above 4 GiB (0x4_0000_0000), which would make
 * every DMA address a 64-bit "CPU address + 16 GiB".  This stack is 32-bit
 * and promises its callers the opposite, that a Fast RAM address is its own
 * bus address (PRM_PCIToHostOffset is 0); drivers hand a device the CPU
 * address unchanged.  So the window is placed at base 0 instead: same
 * memory, bus address == CPU address.
 *
 * The window also stops at 2 GiB.  Emu68 gives the 68k side no RAM beyond
 * that, and it keeps the window below the outbound window and the MSI
 * target, which share the 32-bit PCI space with it.
 */
#define BCM2711_DMA_WIN_END 0x80000000ULL /* CPU address the window stops at */

static s32 bcm2711_describe_inbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	struct dt_pci_ranges it;
	struct dt_pci_range dma; /* the first record only: the bridge gets one window */

	if (!dt_pci_ranges_open(DeviceTreeBase, node, "dma-ranges", &it) || !dt_pci_ranges_next(&it, &dma) ||
		dma.size == 0 || dma.cpu >= BCM2711_DMA_WIN_END)
	{
		Kprintf("[pcie] %s: dma-ranges is missing, empty or beyond 2 GiB\n", pcie->hb.hb_Name);
		return -EINVAL;
	}

	u64 size = dma.size;
	if (size > BCM2711_DMA_WIN_END - dma.cpu)
		size = BCM2711_DMA_WIN_END - dma.cpu;

	brcm_window_set_u64(pcie->inbound.pw_BusAddr, dma.cpu);
	brcm_window_set_u64(pcie->inbound.pw_CPUAddr, dma.cpu);
	brcm_window_set_u64(pcie->inbound.pw_Size, size);
	return 0;
}

/*
 * The outbound windows: each memory record of "ranges".
 *
 * The CPU side of a window lies above 4 GiB (0x6_0000_0000 on the Pi 4).
 * Emu68 maps that span into the 68k's address space and says where in three
 * properties it adds to the node: emu68,pci-mmio-phys, -virt and -size.  A
 * window outside the span cannot be reached by the 68k and is left out.
 */
static s32 bcm2711_describe_outbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	APTR phys_prop = DT_FindProperty(node, (CONST_STRPTR) "emu68,pci-mmio-phys");
	if (phys_prop == NULL)
	{
		Kprintf("[pcie] %s: no emu68,pci-mmio-phys: this Emu68 does not map the PCI windows\n", pcie->hb.hb_Name);
		return -EINVAL;
	}
	u64 mmio_phys = DT_GetNumber(DT_GetPropValue(phys_prop), DT_GetPropLen(phys_prop) / sizeof(__be32));
	u8 *mmio_virt = (u8 *)DT_GetPropertyValueULONG(DeviceTreeBase, node, "emu68,pci-mmio-virt", 0);
	u64 mmio_size = DT_GetPropertyValueULONG(DeviceTreeBase, node, "emu68,pci-mmio-size", SZ_64M);

	struct dt_pci_ranges it;
	if (!dt_pci_ranges_open(DeviceTreeBase, node, "ranges", &it))
	{
		Kprintf("[pcie] %s: no usable ranges property\n", pcie->hb.hb_Name);
		return -EINVAL;
	}

	struct dt_pci_range r;
	while (dt_pci_ranges_next(&it, &r) && pcie->hb.hb_OutboundCount < BRCM_NUM_PCIE_OUT_WINS)
	{
		u32 space = r.attr & DT_PCI_ATTR_SPACE;
		if (space != DT_PCI_SPACE_MEM32 && space != DT_PCI_SPACE_MEM64)
			continue; /* the bridge has no I/O windows */
		if (r.size == 0 || r.cpu < mmio_phys || r.cpu + r.size > mmio_phys + mmio_size)
			continue;

		struct PCIWindow *win = &pcie->outbound[pcie->hb.hb_OutboundCount++];
		win->pw_Flags = (r.attr & DT_PCI_ATTR_PREFETCH) ? PCIWF_PREFETCH : 0;
		brcm_window_set_u64(win->pw_BusAddr, r.bus);
		brcm_window_set_u64(win->pw_CPUAddr, r.cpu);
		brcm_window_set_u64(win->pw_Size, r.size);
		win->pw_Virtual = mmio_virt + (ULONG)(r.cpu - mmio_phys);
	}

	if (pcie->hb.hb_OutboundCount == 0)
	{
		Kprintf("[pcie] %s: no memory window inside Emu68's mapping\n", pcie->hb.hb_Name);
		return -EINVAL;
	}
	return 0;
}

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

	/* "interrupts": the first is the bridge's own, the second the MSI line */
	pcie->msi_gic_irq = DT_GetInterrupt(DeviceTreeBase, node, 1);
	for (u32 pin = 1; pin <= 4; pin++)
		pcie->pin_gic_irq[pin - 1] = dt_pci_pin_interrupt(DeviceTreeBase, node, 0, pin);

	s32 ret = bcm2711_describe_inbound(pcie, DeviceTreeBase, node);
	if (ret == 0)
		ret = bcm2711_describe_outbound(pcie, DeviceTreeBase, node);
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
