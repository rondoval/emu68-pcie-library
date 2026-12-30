// SPDX-License-Identifier: GPL-2.0-only
/*
 * The windows of a PCI-to-PCI bridge.  See pci_bridge.h.
 */

#include <pci.h>
#include <pci_bridge.h>
#include <pci_io.h>

#define MEMORY_GRANULE 0x100000u /* unit of the memory windows in bytes */
#define IO_GRANULE 0x1000u		 /* unit of the I/O window in bytes */

/**
 * pci_bridge_read_memory() - Read the lower 32 bits of a memory window
 * @bridge:       PCI-to-PCI bridge
 * @base_offset:  PCI_MEMORY_BASE or PCI_PREF_MEMORY_BASE
 * @limit_offset: PCI_MEMORY_LIMIT or PCI_PREF_MEMORY_LIMIT
 * @type:         Receives the type bits of the base register.  In the
 *                prefetchable window, PCI_PREF_RANGE_TYPE_64 means that there are
 *                registers for the upper 32 bits
 * @window:       Receives the addresses
 */
static void pci_bridge_read_memory(struct pci_device *bridge, u32 base_offset, u32 limit_offset, u32 *type,
								   struct pci_bridge_window *window)
{
	u16 base, limit;

	pci_read_config16(bridge, base_offset, &base);
	pci_read_config16(bridge, limit_offset, &limit);
	*type = base & PCI_PREF_RANGE_TYPE_MASK;
	window->first = (u32)(base & PCI_MEMORY_RANGE_MASK) << 16;
	window->last = ((u32)(limit & PCI_MEMORY_RANGE_MASK) << 16) | (MEMORY_GRANULE - 1);
}

/**
 * pci_bridge_read_io() - Read the I/O window
 * @bridge: PCI-to-PCI bridge
 * @window: Receives the addresses
 */
static void pci_bridge_read_io(struct pci_device *bridge, struct pci_bridge_window *window)
{
	u8 base, limit;
	u16 upper_base = 0, upper_limit = 0;

	pci_read_config8(bridge, PCI_IO_BASE, &base);
	pci_read_config8(bridge, PCI_IO_LIMIT, &limit);
	if ((base & PCI_IO_RANGE_TYPE_MASK) == PCI_IO_RANGE_TYPE_32)
	{
		pci_read_config16(bridge, PCI_IO_BASE_UPPER16, &upper_base);
		pci_read_config16(bridge, PCI_IO_LIMIT_UPPER16, &upper_limit);
	}
	window->first = ((u32)upper_base << 16) | (u32)(base & PCI_IO_RANGE_MASK) << 8;
	window->last = ((u32)upper_limit << 16) | (u32)(limit & PCI_IO_RANGE_MASK) << 8 | (IO_GRANULE - 1);
}

/* pci_bridge_read_window() - see pci_bridge.h */
BOOL pci_bridge_read_window(struct pci_device *bridge, enum pci_bridge_window_kind kind, struct pci_bridge_window *window)
{
	u32 type;

	if (kind == PCI_BRIDGE_IO)
		pci_bridge_read_io(bridge, window);
	else if (kind == PCI_BRIDGE_MEMORY)
		pci_bridge_read_memory(bridge, PCI_MEMORY_BASE, PCI_MEMORY_LIMIT, &type, window);
	else
	{
		pci_bridge_read_memory(bridge, PCI_PREF_MEMORY_BASE, PCI_PREF_MEMORY_LIMIT, &type, window);
		if (type == PCI_PREF_RANGE_TYPE_64)
		{
			u32 upper_base, upper_limit;

			pci_read_config32(bridge, PCI_PREF_BASE_UPPER32, &upper_base);
			pci_read_config32(bridge, PCI_PREF_LIMIT_UPPER32, &upper_limit);
			window->first |= (u64)upper_base << 32;
			window->last |= (u64)upper_limit << 32;
		}
	}

	/* To close a window, its base is set above its limit.  If both registers are 0, nobody
	 * has set the window. */
	return window->first != 0 && window->first <= window->last;
}
