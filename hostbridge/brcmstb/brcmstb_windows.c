// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom STB PCIe host bridge: the windows, from a device tree with
 * "guest-ranges".
 *
 * Both kinds of window come from the bridge's node, "ranges" the outbound ones
 * and "dma-ranges" the inbound one.  On such a tree they are what Emu68 wants
 * the bridge to do, and the buses above the bridge lead to 68k addresses.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#include <clib/devicetree_protos.h>
#else
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/devicetree.h>
#endif

#include <brcmstb.h>
#include <debug.h>
#include <devtree.h>
#include <errors.h>
#include <pci_dt.h>

/**
 * brcm_inbound_is_possible() - Test whether the bridge can make the window of a record.
 * @dma: The record of "dma-ranges".
 *
 * The memory behind RC_BAR2 starts at CPU address 0, its size is a power of
 * two, and it sits at a multiple of its size in PCI space (Linux:
 * brcm_pcie_get_inbound_wins()).  The BCM2712 could start at another CPU
 * address; no tree asks for that, and brcm_pcie_setup_inbound() does not do it.
 * A message-signalled interrupt is a write to an address no window may cover,
 * or it would end in RAM.
 *
 * Return: TRUE if it can.
 */
static BOOL brcm_inbound_is_possible(const struct dt_pci_range *dma)
{
	const u64 last = dma->size - 1; /* the last byte's offset; also the bits below a power of two */

	return dma->size != 0 && (dma->size & last) == 0 && dma->cpu == 0 && (dma->bus & last) == 0 &&
		   (BRCM_MSI_TARGET_ADDR_LT_4GB < dma->bus || BRCM_MSI_TARGET_ADDR_LT_4GB - dma->bus > last);
}

/* Described in brcmstb.h */
s32 brcm_pcie_set_inbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, const struct dt_pci_range *dma,
						  brcm_find_ram_fn find_ram)
{
	if (!brcm_inbound_is_possible(dma))
	{
		Kprintf("[pcie] %s: the bridge cannot make this inbound window: PCI 0x%lx%08lx, CPU 0x%lx%08lx, size 0x%lx%08lx\n",
				pcie->hb.hb_Name, u64_hi32(dma->bus), u64_lo32(dma->bus), u64_hi32(dma->cpu), u64_lo32(dma->cpu),
				u64_hi32(dma->size), u64_lo32(dma->size));
		return -EINVAL;
	}

	struct dt_dma_window ram;
	if (!find_ram(DeviceTreeBase, node, dma->size, &ram))
		return -EINVAL;

	/* Cut the block to the bridge's window.  The window starts at CPU address 0 (brcm_inbound_is_possible()),
	 * so the block's CPU address is also its distance from the window's start, and only its end can stick out. */
	const u64 start = ram.start + ram.offset;
	u64 size = ram.end - ram.start;
	if (size > dma->size - start)
		size = dma->size - start;

	/* For the bridge's registers */
	brcm_window_set_u64(pcie->inbound.pw_BusAddr, dma->bus);
	brcm_window_set_u64(pcie->inbound.pw_CPUAddr, dma->cpu);
	brcm_window_set_u64(pcie->inbound.pw_Size, dma->size);

	/* For pcie.library: it takes PRM_DMAOffset from here, pw_BusAddr less pw_Virtual */
	brcm_window_set_u64(pcie->reach.pw_BusAddr, dma->bus + start);
	brcm_window_set_u64(pcie->reach.pw_CPUAddr, start);
	brcm_window_set_u64(pcie->reach.pw_Size, size);
	pcie->reach.pw_Virtual = (APTR)ram.start;
	pcie->hb.hb_Inbound = &pcie->reach;
	return 0;
}

/* Described in brcmstb.h */
s32 brcm_pcie_describe_outbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, brcm_translate_fn translate)
{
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
		if ((space != DT_PCI_SPACE_MEM32 && space != DT_PCI_SPACE_MEM64) || r.size == 0)
			continue; /* the bridge has no I/O windows */

		u8 *virt = translate(DeviceTreeBase, node, &r);
		if (virt == NULL)
			continue;

		struct PCIWindow *win = &pcie->outbound[pcie->hb.hb_OutboundCount++];
		win->pw_Flags = (r.attr & DT_PCI_ATTR_PREFETCH) ? PCIWF_PREFETCH : 0;
		brcm_window_set_u64(win->pw_BusAddr, r.bus);
		brcm_window_set_u64(win->pw_CPUAddr, r.cpu);
		brcm_window_set_u64(win->pw_Size, r.size);
		win->pw_Virtual = virt;
	}

	if (pcie->hb.hb_OutboundCount == 0)
	{
		Kprintf("[pcie] %s: no memory window the 68k reaches\n", pcie->hb.hb_Name);
		return -EINVAL;
	}
	return 0;
}
