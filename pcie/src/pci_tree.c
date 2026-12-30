// SPDX-License-Identifier: GPL-2.0-only
/*
 * What the device tree says about the devices behind a host bridge.  See
 * pci_tree.h.
 */

#ifdef __INTELLISENSE__
#include <clib/devicetree_protos.h>
#else
#define __NOLIBBASE__
#include <proto/devicetree.h>
#endif

#include <pci.h>
#include <debug.h>
#include <devtree.h>
#include <pci_bar.h>
#include <pci_bridge.h>
#include <pci_dt.h>
#include <pci_io.h>
#include <pci_tree.h>

#define MEM_SIZE_MIN 16u /* smallest memory BAR in bytes: the low four bits of the register are not address bits */
#define IO_SIZE_MIN 4u	 /* smallest I/O BAR in bytes: the same for its low two bits */

#define SKIP_NONE PCI_BARS_MAX /* for pci_device_is_in_range(): not the index of any BAR */

/**
 * struct pci_reg_record - A record of "reg", as it is in the device tree
 *
 * The first record is about the device, each of the others about one BAR.
 */
struct pci_reg_record
{
	__be32 attr;	   /* device and function number, and offset of the BAR register, see pci_dt.h */
	__be32 address[2]; /* not used: only BARs with a fixed address have it here */
	__be32 size[2];	   /* size of the BAR in bytes, upper half first */
};

/**
 * struct pci_assigned_record - A record of "assigned-addresses", as it is in the device tree
 */
struct pci_assigned_record
{
	__be32 attr;	   /* address space, and offset of the BAR register, see pci_dt.h */
	__be32 address[2]; /* PCI address of the BAR, upper half first */
	__be32 size[2];	   /* size of the BAR in bytes, upper half first */
};

#define RECORD_CELLS 5u /* length of a record of either property */
_Static_assert(sizeof(struct pci_reg_record) == RECORD_CELLS * sizeof(__be32), "the layout in the device tree");
_Static_assert(sizeof(struct pci_assigned_record) == RECORD_CELLS * sizeof(__be32), "the layout in the device tree");

/**
 * struct pci_live_bar - What the registers of a device say about a BAR
 *
 * The registers do not contain the size.
 */
struct pci_live_bar
{
	BOOL io;			/* TRUE for I/O space, FALSE for memory space */
	BOOL is64;			/* TRUE if the BAR has 64 bits and also uses the next register */
	pci_addr_t address; /* PCI address, 0 if none is assigned */
};

/* pci_tree_find_node() - see pci_tree.h */
APTR pci_tree_find_node(const struct pci_device *dev)
{
	APTR DeviceTreeBase = dev->bus->controller->device_tree;
	APTR bus_node = dev->bus->tree_node;

	if (bus_node == NULL) /* DT_GetChild() would return the children of the root node */
		return NULL;
	for (APTR node = DT_GetChild(bus_node, NULL); node != NULL; node = DT_GetChild(bus_node, node))
	{
		APTR prop = DT_FindProperty(node, (CONST_STRPTR) "reg");
		if (prop == NULL || DT_GetPropLen(prop) < sizeof(struct pci_reg_record))
			continue;

		const struct pci_reg_record *reg = DT_GetPropValue(prop);
		if ((be32(reg->attr) & DT_PCI_ATTR_DEVFN) == dev->devfn)
			return node;
	}
	return NULL;
}

/**
 * pci_tree_find_record() - Find the record of a BAR in a property
 * @DeviceTreeBase: devicetree.resource
 * @node:           Node of the device
 * @property:       "reg" or "assigned-addresses"
 * @offset:         Offset of the BAR register in configuration space
 *
 * Return: the record, a struct pci_reg_record or a struct pci_assigned_record in
 * the device tree; NULL if there is none or the node does not have the property
 */
static const void *pci_tree_find_record(APTR DeviceTreeBase, APTR node, const char *property, u32 offset)
{
	APTR prop = DT_FindProperty(node, (CONST_STRPTR)property);
	if (prop == NULL)
		return NULL;

	const __be32 *record = DT_GetPropValue(prop);
	for (u32 left = DT_GetPropLen(prop) / sizeof(__be32); left >= RECORD_CELLS; left -= RECORD_CELLS)
	{
		/* The first cell has the attributes in both properties */
		if ((be32(record[0]) & DT_PCI_ATTR_REGISTER) == offset)
			return record;
		record += RECORD_CELLS;
	}
	return NULL;
}

/**
 * pci_parse_live_bar() - Get the type and the address of a BAR from its registers
 * @address: Contents of all BAR registers of the device
 * @index:   Index of the BAR
 * @count:   Number of BAR registers
 *
 * Return: the type and the address
 */
static struct pci_live_bar pci_parse_live_bar(const u32 *address, u32 index, u32 count)
{
	const u32 low = address[index];
	struct pci_live_bar bar = {.io = (low & PCI_BASE_ADDRESS_SPACE) != 0};

	bar.is64 = !bar.io && index + 1 < count && (low & PCI_BASE_ADDRESS_MEM_TYPE_MASK) == PCI_BASE_ADDRESS_MEM_TYPE_64;
	bar.address = low & (bar.io ? PCI_BASE_ADDRESS_IO_MASK : PCI_BASE_ADDRESS_MEM_MASK);
	if (bar.is64)
		bar.address |= (u64)address[index + 1] << 32;
	return bar;
}

/**
 * pci_bridge_window_has() - Check if an address range is in a window of a bridge
 * @bridge: PCI-to-PCI bridge
 * @io:     TRUE if @range is in I/O space, FALSE if it is in memory space
 * @range:  PCI addresses to look for
 * @whole:  TRUE if all of the range has to be in one window, FALSE if one
 *          address in a window is enough
 *
 * Return: TRUE if there is such a window
 */
static BOOL pci_bridge_window_has(struct pci_device *bridge, BOOL io, const struct pci_bridge_window *range, BOOL whole)
{
	const enum pci_bridge_window_kind end = io ? PCI_BRIDGE_IO : PCI_BRIDGE_PREFETCH;

	for (enum pci_bridge_window_kind kind = io ? PCI_BRIDGE_IO : PCI_BRIDGE_MEMORY; kind <= end; kind++)
	{
		struct pci_bridge_window window;

		if (!pci_bridge_read_window(bridge, kind, &window))
			continue;
		if (whole ? range->first >= window.first && range->last <= window.last
				  : range->first <= window.last && range->last >= window.first)
			return TRUE;
	}
	return FALSE;
}

/**
 * pci_device_is_in_range() - Check if a device uses addresses in a range
 * @other: Device to check
 * @skip:  Index of a BAR of @other that is not checked, or SKIP_NONE
 * @io:    TRUE if @range is in I/O space, FALSE if it is in memory space
 * @range: PCI addresses
 *
 * The size of the BARs of @other is not known, so only their first address is
 * checked.  For a PCI-to-PCI bridge, its windows are checked too, because the
 * devices behind it have their addresses there.
 *
 * Return: TRUE if a BAR starts in the range or a window overlaps with it
 */
static BOOL pci_device_is_in_range(struct pci_device *other, u32 skip, BOOL io, const struct pci_bridge_window *range)
{
	u32 address[PCI_BARS_MAX];

	for (u32 i = 0; i < other->bars_num; i++)
		pci_read_config32(other, PCI_BASE_ADDRESS_0 + i * 4, &address[i]);
	for (u32 i = 0; i < other->bars_num; i++)
	{
		const struct pci_live_bar bar = pci_parse_live_bar(address, i, other->bars_num);

		if (i != skip && bar.io == io && bar.address != 0 && bar.address >= range->first && bar.address <= range->last)
			return TRUE;
		if (bar.is64)
			i++;
	}
	return other->header_type == PCI_HEADER_TYPE_BRIDGE && pci_bridge_window_has(other, io, range, FALSE);
}

/**
 * pci_range_is_own() - Check that no other device uses addresses in the range of a BAR
 * @dev:   Device that has the BAR
 * @index: Index of the BAR
 * @io:    TRUE for an I/O BAR, FALSE for a memory BAR
 * @range: PCI addresses of the BAR, calculated with the size from the device tree
 *
 * If the size in the tree is too large, the range can include registers of
 * another device.  Two checks are enough to find this:
 *
 *   - All bridges between the device and the root bus have to forward the whole
 *     range.  This excludes the devices on other branches of the PCI hierarchy.
 *   - On the bus of the device, no BAR may start in the range, and no window of
 *     a bridge may overlap with it.  The start is sufficient: a BAR is aligned to
 *     its size, so if two BARs overlap, one of them starts inside the other.
 *
 * Return: TRUE if only the BAR uses the range
 */
static BOOL pci_range_is_own(struct pci_device *dev, u32 index, BOOL io, const struct pci_bridge_window *range)
{
	for (const struct pci_bus *bus = dev->bus; bus->pci_bridge != NULL; bus = bus->parent)
	{
		if (!pci_bridge_window_has(bus->pci_bridge, io, range, TRUE))
			return FALSE;
	}
	for (struct MinNode *node = dev->bus->devices.mlh_Head; node->mln_Succ; node = node->mln_Succ)
	{
		struct pci_device *other = (struct pci_device *)node;

		/* The BAR itself is in its range, but the other BARs of its device must not be */
		const u32 skip = other == dev ? index : SKIP_NONE;
		if (pci_device_is_in_range(other, skip, io, range))
			return FALSE;
	}
	return TRUE;
}

/**
 * pci_size_is_possible() - Check if a BAR can have a size
 * @bar:  Type and address of the BAR
 * @size: Size in bytes
 *
 * The size of a BAR is a power of two, and its address is a multiple of the size.
 *
 * Return: TRUE if the size is possible
 */
static BOOL pci_size_is_possible(const struct pci_live_bar *bar, u64 size)
{
	if (size < (bar->io ? IO_SIZE_MIN : MEM_SIZE_MIN) || (size & (size - 1)) != 0)
		return FALSE;
	if ((bar->address & (size - 1)) != 0)
		return FALSE;
	return bar->is64 || (size >> 32) == 0;
}

/**
 * pci_tree_address_matches() - Compare "assigned-addresses" with the registers of a BAR
 * @DeviceTreeBase: devicetree.resource
 * @node:           Node of the device
 * @offset:         Offset of the BAR register in configuration space
 * @bar:            Type and address of the BAR, from its registers
 * @size:           Size of the BAR, from "reg"
 *
 * Return: TRUE if the property has the same address, address space and size, or
 * if it has no record of the BAR and the BAR has no address
 */
static BOOL pci_tree_address_matches(APTR DeviceTreeBase, APTR node, u32 offset, const struct pci_live_bar *bar, u64 size)
{
	const struct pci_assigned_record *assigned = pci_tree_find_record(DeviceTreeBase, node, "assigned-addresses", offset);
	if (assigned == NULL)
		return bar->address == 0;

	const BOOL io = (be32(assigned->attr) & DT_PCI_ATTR_SPACE) == DT_PCI_SPACE_IO;
	return io == bar->io && CDT_ReadCells(assigned->address, 2) == bar->address && CDT_ReadCells(assigned->size, 2) == size;
}

/**
 * pci_tree_find_size() - Get the size of a BAR from the device tree
 * @dev:   Device
 * @node:  Node of the device
 * @index: Index of the BAR
 * @bar:   Type and address of the BAR, from its registers
 *
 * Return: the size in bytes; 0 if the tree does not have it, or if the tree does
 * not match the registers of the device and of the devices around it
 */
static u64 pci_tree_find_size(struct pci_device *dev, APTR node, u32 index, const struct pci_live_bar *bar)
{
	APTR DeviceTreeBase = dev->bus->controller->device_tree;
	const u32 offset = PCI_BASE_ADDRESS_0 + index * 4;
	const u8 type = bar->io ? PCI_REGION_IO : PCI_REGION_MEM;
	const struct pci_reg_record *reg = pci_tree_find_record(DeviceTreeBase, node, "reg", offset);
	if (reg == NULL)
		return 0;

	const u64 size = CDT_ReadCells(reg->size, 2);
	if (!pci_size_is_possible(bar, size) || !pci_tree_address_matches(DeviceTreeBase, node, offset, bar, size))
		return 0;
	if (bar->address == 0)
		return size;

	/* The end is only checked if the start is in a window of the host bridge.  Otherwise the BAR is not
	 * used, and its size does not matter. */
	const struct pci_bridge_window range = {bar->address, bar->address + size - 1};
	if (pci_bus_in_window(dev, bar->address, 1, type) && !pci_bus_in_window(dev, bar->address, size, type))
		return 0;
	return pci_range_is_own(dev, index, bar->io, &range) ? size : 0;
}

/* pci_tree_read_sizes() - see pci_tree.h */
BOOL pci_tree_read_sizes(struct pci_device *dev, APTR node, const u32 *address, u32 *response)
{
	APTR DeviceTreeBase = dev->bus->controller->device_tree;

	if (node == NULL || DT_FindProperty(node, (CONST_STRPTR) "assigned-addresses") == NULL)
		return FALSE;

	for (u32 i = 0; i < dev->bars_num; i++)
	{
		const struct pci_live_bar bar = pci_parse_live_bar(address, i, dev->bars_num);

		/* A register that contains 0 is either a BAR without an address, which "reg" has, or not a BAR */
		response[i] = 0;
		if (address[i] == 0 && pci_tree_find_record(DeviceTreeBase, node, "reg", PCI_BASE_ADDRESS_0 + i * 4) == NULL)
			continue;

		const u64 size = pci_tree_find_size(dev, node, i, &bar);
		if (size == 0)
		{
			Kprintf("[pcie] %s: %s: the device tree does not match BAR %ld, sizing the device instead\n", __func__, dev->name, i);
			return FALSE;
		}

		/* The register would contain ones in the address bits, and the type bits as they are */
		const u32 flag_bits = bar.io ? ~PCI_BASE_ADDRESS_IO_MASK : ~PCI_BASE_ADDRESS_MEM_MASK;
		const u64 ones = ~(size - 1);

		response[i] = u64_lo32(ones) | (address[i] & flag_bits);
		if (bar.is64)
			response[++i] = u64_hi32(ones);
	}
	return TRUE;
}
