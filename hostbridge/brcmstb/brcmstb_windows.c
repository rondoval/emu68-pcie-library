// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom STB PCIe host bridge: the windows, from the device tree.
 *
 * The bridge's node lists the outbound windows in "ranges" and the inbound ones
 * in "dma-ranges".  The first inbound window is for the RAM.  There can be a
 * second one, to the interrupt controller that receives message interrupts.
 *
 * In a tree with "guest-ranges" these properties are what Emu68 wants the
 * bridge to be programmed with, and the "ranges" of the buses above the bridge
 * translate to 68k addresses.  Without it they are the firmware's.  Then
 * brcm_pcie_set_inbound_legacy() sets the inbound window, and each module has its
 * own way to find the outbound one.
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
 * brcm_window_is_aligned() - Test the rule that every inbound window of the bridge has to follow.
 * @window: The record of "dma-ranges".
 *
 * Return: TRUE if the size is a power of two, and both addresses are multiples of the size.
 */
static BOOL brcm_window_is_aligned(const struct dt_pci_range *window)
{
	const u64 offset_bits = window->size - 1; /* for a power of two, the bits below it */

	return window->size != 0 && (window->size & offset_bits) == 0 && (window->bus & offset_bits) == 0 &&
		   (window->cpu & offset_bits) == 0;
}

/**
 * brcm_inbound_is_possible() - Test whether the bridge can be programmed with the window for the RAM.
 * @dma: The record of "dma-ranges".
 *
 * Besides brcm_window_is_aligned(), the memory behind RC_BAR2 starts at CPU
 * address 0 (Linux: brcm_pcie_get_inbound_wins()).  The BCM2712 could start at
 * another CPU address; no tree asks for that, and brcm_pcie_setup_inbound()
 * does not do it.  The window must not cover the address of the bridge's own
 * message slots, or the messages would be written to RAM.
 *
 * Return: TRUE if it can.
 */
static BOOL brcm_inbound_is_possible(const struct dt_pci_range *dma)
{
	return brcm_window_is_aligned(dma) && dma->cpu == 0 &&
		   (BRCM_MSI_TARGET_ADDR_LT_4GB < dma->bus || BRCM_MSI_TARGET_ADDR_LT_4GB - dma->bus >= dma->size);
}

/**
 * brcm_find_ram() - Find the RAM in the inbound window, as the bus above the bridge has it.
 * @DeviceTreeBase: devicetree.resource.
 * @node: The bridge's node.
 * @window_size: The size of the inbound window, which starts at CPU address 0.
 * @ram: Receives the 68k addresses of the RAM, and the offset to its CPU addresses.
 *
 * The bus can have several ranges of 68k addresses, and more than one with the
 * first byte of /memory: the RAM's is the one that begins in the window.  So
 * CDT_FindDMARange(), which returns the first match, does not do here.
 *
 * Return: TRUE; FALSE if no range has the RAM at CPU addresses that begin in the window.
 */
static BOOL brcm_find_ram(APTR DeviceTreeBase, APTR node, u64 window_size, struct dt_dma_window *ram)
{
	APTR memory = DT_OpenKey((CONST_STRPTR) "/memory");
	const u32 address = (u32)CDT_GetRegAddress(DeviceTreeBase, memory, 0);
	DT_CloseKey(memory);

	if (address == 0)
		return FALSE;
	for (u32 index = 0; CDT_GetDMARange(DeviceTreeBase, node, index, ram); index++)
	{
		if (address >= ram->start && address < ram->end && ram->start + ram->offset < window_size)
			return TRUE;
	}
	return FALSE;
}

/* Described in brcmstb.h */
s32 brcm_pcie_set_inbound(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node, const struct dt_pci_range *dma)
{
	if (!brcm_inbound_is_possible(dma))
	{
		Kprintf("[pcie] %s: the bridge cannot make this inbound window: PCI 0x%lx%08lx, CPU 0x%lx%08lx, size 0x%lx%08lx\n",
				pcie->hb.hb_Name, u64_hi32(dma->bus), u64_lo32(dma->bus), u64_hi32(dma->cpu), u64_lo32(dma->cpu),
				u64_hi32(dma->size), u64_lo32(dma->size));
		return -EINVAL;
	}

	struct dt_dma_window ram;
	if (!brcm_find_ram(DeviceTreeBase, node, dma->size, &ram))
		return -EINVAL;

	/* Cut the block to the bridge's window.  The window starts at CPU address 0 (brcm_inbound_is_possible()),
	 * so the block's CPU address is also its distance from the window's start, and only its end can stick out. */
	const u64 start = ram.start + ram.offset;
	u64 size = ram.end - ram.start;
	if (size > dma->size - start)
		size = dma->size - start;

	/* For the bridge's registers */
	brcm_window_set(&pcie->inbound, dma->bus, dma->cpu, dma->size);

	/* For pcie.library: it takes PRM_DMAOffset from here, pw_BusAddr less pw_Virtual */
	brcm_window_set(&pcie->reach, dma->bus + start, start, size);
	pcie->reach.pw_Virtual = (APTR)ram.start;
	pcie->hb.hb_Inbound = &pcie->reach;
	return 0;
}

/* The end of the inbound window without "guest-ranges" */
#define BRCM_LEGACY_INBOUND_END 0x80000000ULL /* CPU address the window stops at */

/* Described in brcmstb.h */
s32 brcm_pcie_set_inbound_legacy(struct brcm_pcie *pcie, const struct dt_pci_range *dma)
{
	if (dma->size == 0 || dma->cpu >= BRCM_LEGACY_INBOUND_END)
		return -EINVAL;

	u64 size = dma->size;
	if (size > BRCM_LEGACY_INBOUND_END - dma->cpu)
		size = BRCM_LEGACY_INBOUND_END - dma->cpu;

	brcm_window_set(&pcie->inbound, dma->cpu, dma->cpu, size);
	pcie->inbound.pw_Virtual = (APTR)(ULONG)dma->cpu;
	return 0;
}

#define DT_DEFAULT_ADDRESS_CELLS 2u /* 32-bit cells of an address on a bus without "#address-cells" */

/**
 * brcm_block_address() - Read the CPU address of a block's registers.
 * @DeviceTreeBase: devicetree.resource.
 * @bridge: The bridge's node.
 * @block: The block's node.
 * @address: Receives the address in the block's first "reg".
 *
 * Return: TRUE; FALSE if the block has no "reg", or is not on the same bus as the bridge. Its
 * address could then not be compared with the CPU addresses in the bridge's "dma-ranges".
 */
static BOOL brcm_block_address(APTR DeviceTreeBase, APTR bridge, APTR block, u64 *address)
{
	APTR bus = DT_GetParent(bridge);
	if (DT_GetParent(block) != bus)
		return FALSE;

	APTR reg = DT_FindProperty(block, (CONST_STRPTR) "reg");
	const u32 cells = CDT_GetPropULONG(DeviceTreeBase, bus, "#address-cells", DT_DEFAULT_ADDRESS_CELLS);
	if (reg == NULL || cells == 0 || DT_GetPropLen(reg) < cells * sizeof(__be32))
		return FALSE;

	*address = CDT_ReadCells((const __be32 *)DT_GetPropValue(reg), cells);
	return TRUE;
}

/**
 * brcm_find_message_window() - Find the inbound window to a block.
 * @DeviceTreeBase: devicetree.resource.
 * @bridge: The bridge's node.
 * @block: The block's node.
 * @window: Receives the record of "dma-ranges" whose CPU address is the block's.
 *
 * Return: TRUE; FALSE without such a record, or if the bridge cannot be programmed with it.
 */
static BOOL brcm_find_message_window(APTR DeviceTreeBase, APTR bridge, APTR block, struct dt_pci_range *window)
{
	u64 address;
	struct dt_pci_ranges it;

	if (!brcm_block_address(DeviceTreeBase, bridge, block, &address) ||
		!dt_pci_ranges_open(DeviceTreeBase, bridge, "dma-ranges", &it))
		return FALSE;

	while (dt_pci_ranges_next(&it, window))
	{
		if (window->cpu == address)
			return brcm_window_is_aligned(window) && brcm_pcie_encode_ibar_size(window->size) != 0;
	}
	return FALSE;
}

/* Described in brcmstb.h */
void brcm_pcie_describe_message_window(struct brcm_pcie *pcie, APTR DeviceTreeBase, APTR node)
{
	struct dt_reference block;
	if (!CDT_GetReference(DeviceTreeBase, node, "msi-parent", NULL, 0, &block) || block.key == node)
		return; /* the bridge receives the messages itself */

	struct dt_pci_range window;
	if (!brcm_find_message_window(DeviceTreeBase, node, block.key, &window))
	{
		Kprintf("[pcie] %s: cannot use %s for message interrupts: dma-ranges has no usable window to it\n",
				pcie->hb.hb_Name, DT_GetKeyName(block.key));
		return;
	}
	brcm_window_set(&pcie->message, window.bus, window.cpu, window.size);
	pcie->hb.hb_MsgBlock = block.key;
	pcie->hb.hb_MsgWindow = &pcie->message;
}

/* Described in brcmstb.h */
u8 *brcm_pcie_translate(APTR DeviceTreeBase, APTR node, const struct dt_pci_range *range)
{
	return CDT_GetBusAddress(DeviceTreeBase, node, range->bus, range->size);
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
		brcm_window_set(win, r.bus, r.cpu, r.size);
		win->pw_Virtual = virt;
	}

	if (pcie->hb.hb_OutboundCount == 0)
	{
		Kprintf("[pcie] %s: no memory window the 68k reaches\n", pcie->hb.hb_Name);
		return -EINVAL;
	}
	return 0;
}
