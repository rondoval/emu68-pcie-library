// SPDX-License-Identifier: GPL-2.0-only
/*
 * The PCI properties of a device-tree host bridge node.  See pci_dt.h.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#include <clib/devicetree_protos.h>
#else
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/devicetree.h>
#endif

#include <debug.h>
#include <devtree.h>
#include <pci_dt.h>

#define DT_PCI_ATTR_CELLS 1 /* attribute cells in front of a PCI address */
#define DT_PCI_ATTR_DEVFN_SHIFT 8 /* dddddfff in the attribute cell */

#define GIC_SPI 0			/* a GIC interrupt specifier's type cell: shared peripheral interrupt */
#define GIC_SPI_FIRST 32	/* the GIC's number of SPI 0 */
#define GIC_INT_CELLS_MIN 2 /* type and number; a third cell carries the trigger */

BOOL dt_pci_ranges_open(APTR DeviceTreeBase, APTR node, const char *propname, struct dt_pci_ranges *it)
{
	APTR prop = DT_FindProperty(node, (CONST_STRPTR)propname);
	if (prop == NULL)
		return FALSE;

	it->next = DT_GetPropValue(prop);
	it->cells_left = DT_GetPropLen(prop) / sizeof(__be32);
	it->pci_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, node, "#address-cells", 0);
	it->cpu_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, DT_GetParent(node), "#address-cells", 2);
	it->size_cells = DT_GetPropertyValueULONG(DeviceTreeBase, node, "#size-cells", 1);
	it->record_cells = it->pci_addr_cells + it->cpu_addr_cells + it->size_cells;

	/* A PCI node states its address length; the generic default would be wrong */
	return it->pci_addr_cells > DT_PCI_ATTR_CELLS;
}

BOOL dt_pci_ranges_next(struct dt_pci_ranges *it, struct dt_pci_range *r)
{
	if (it->cells_left < it->record_cells)
		return FALSE;

	const __be32 *rec = it->next;
	r->attr = be32(rec[0]);
	r->bus = DT_GetNumber(rec + DT_PCI_ATTR_CELLS, it->pci_addr_cells - DT_PCI_ATTR_CELLS);
	r->cpu = DT_GetNumber(rec + it->pci_addr_cells, it->cpu_addr_cells);
	r->size = DT_GetNumber(rec + it->pci_addr_cells + it->cpu_addr_cells, it->size_cells);

	it->next += it->record_cells;
	it->cells_left -= it->record_cells;
	return TRUE;
}

/*
 * "interrupt-map" is a list of entries
 *
 *   <child unit address> <child interrupt> <parent phandle> <parent unit address> <parent interrupt>
 *
 * The child cells are the bridge node's #address-cells and #interrupt-cells:
 * a PCI address, whose attribute cell holds the device and function, and the
 * pin.  The parent's cells are those of the node the phandle names
 * (#address-cells absent means none, as Linux reads it); for a GIC the
 * interrupt is <type number flags>.  "interrupt-map-mask" has one cell per
 * child cell and says which bits take part in the comparison: bridges that
 * wire all devices alike mask the address away and leave the pin.
 */
s32 dt_pci_pin_interrupt(APTR DeviceTreeBase, APTR node, u32 devfn, u32 pin)
{
	APTR map = DT_FindProperty(node, (CONST_STRPTR) "interrupt-map");
	if (map == NULL)
		return -1;

	const u32 addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, node, "#address-cells", 3);
	const u32 int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, node, "#interrupt-cells", 1);
	const u32 child_cells = addr_cells + int_cells + 1; /* up to and including the phandle */

	/* Without a mask every bit counts */
	APTR mask_prop = DT_FindProperty(node, (CONST_STRPTR) "interrupt-map-mask");
	const __be32 *mask = NULL;
	if (mask_prop != NULL && DT_GetPropLen(mask_prop) >= (addr_cells + int_cells) * sizeof(__be32))
		mask = DT_GetPropValue(mask_prop);
	const u32 attr_mask = mask ? be32(mask[0]) : ~0u;
	const u32 pin_mask = mask ? be32(mask[addr_cells + int_cells - 1]) : ~0u;
	const u32 want_attr = (devfn << DT_PCI_ATTR_DEVFN_SHIFT) & attr_mask;
	const u32 want_pin = pin & pin_mask;

	const __be32 *entry = DT_GetPropValue(map);
	u32 cells_left = DT_GetPropLen(map) / sizeof(__be32);
	APTR root = DT_OpenKey((CONST_STRPTR) "/");
	s32 irq = -1;

	while (cells_left >= child_cells)
	{
		APTR parent = DT_FindByPHandle(DeviceTreeBase, root, be32(entry[child_cells - 1]));
		const u32 parent_addr_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#address-cells", 0);
		const u32 parent_int_cells = DT_GetPropertyValueULONG(DeviceTreeBase, parent, "#interrupt-cells", 0);
		const u32 entry_cells = child_cells + parent_addr_cells + parent_int_cells;
		if (parent == NULL || parent_int_cells < GIC_INT_CELLS_MIN || cells_left < entry_cells)
		{
			Kprintf("[pcie] %s: interrupt-map has an entry with an unusable parent\n", __func__);
			break;
		}

		const __be32 *parent_int = entry + child_cells + parent_addr_cells;
		if (be32(entry[0]) == want_attr && be32(entry[addr_cells + int_cells - 1]) == want_pin &&
			be32(parent_int[0]) == GIC_SPI)
		{
			irq = (s32)(be32(parent_int[1]) + GIC_SPI_FIRST);
			break;
		}

		entry += entry_cells;
		cells_left -= entry_cells;
	}
	DT_CloseKey(root);
	return irq;
}
