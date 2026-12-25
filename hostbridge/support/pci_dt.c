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
