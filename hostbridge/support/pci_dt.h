/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The PCI properties of a device-tree host bridge node, for host bridge
 * modules.  Linked statically into each module.
 */

#ifndef _PCI_DT_H
#define _PCI_DT_H

#include <exec/types.h>
#include <types.h>
#include <byteorder.h>

/*
 * PCI "ranges" and "dma-ranges" are lists of records
 *
 *   <PCI address> <CPU address> <size>
 *
 *   PCI address   the PCI node's #address-cells.  The first cell carries
 *                 attributes and no address bits, the cells after it the
 *                 address, most significant first.
 *   CPU address   the parent node's #address-cells
 *   size          the PCI node's #size-cells
 *
 * "ranges" lists the outbound windows (PCI addresses the CPU can reach),
 * "dma-ranges" the inbound ones (CPU memory a device can reach).
 *
 * The attribute cell is a field of its own, not high bits of the address, so
 * it is read on its own and the address starts after it.  Its bits, most
 * significant first:
 *
 *   npt000ss bbbbbbbb dddddfff rrrrrrrr
 *
 *   n         the address is fixed, not relocatable
 *   p         the memory is prefetchable
 *   t         the address is aliased (memory below 1 MiB, I/O below 64 KiB)
 *   000       reserved, zero
 *   ss        address space: 00 configuration, 01 I/O, 10 32-bit memory,
 *             11 64-bit memory
 *   bbbbbbbb  bus number
 *   ddddd     device number
 *   fff       function number
 *   rrrrrrrr  configuration-space register (the BAR) the address belongs to
 *
 * Bus, device, function and register name one device's BAR, in that device's
 * "reg" or "assigned-addresses".  A range record describes a whole address
 * space, so they are zero there, and only ss and p matter.
 */
#define DT_PCI_ATTR_SPACE 0x03000000 /* ss: which address space */
#define DT_PCI_SPACE_CONFIG 0x00000000
#define DT_PCI_SPACE_IO 0x01000000
#define DT_PCI_SPACE_MEM32 0x02000000
#define DT_PCI_SPACE_MEM64 0x03000000
#define DT_PCI_ATTR_PREFETCH 0x40000000 /* p */

/* One record, as the firmware wrote it */
struct dt_pci_range
{
	u32 attr; /* the PCI address's attribute cell */
	u64 bus;  /* the PCI address */
	u64 cpu;  /* the CPU address */
	u64 size; /* the window's length in bytes */
};

/* A walk over the records of one such property */
struct dt_pci_ranges
{
	const __be32 *next; /* the next record's first cell */
	u32 cells_left;		/* cells from next to the property's end */
	u32 pci_addr_cells; /* #address-cells of the PCI node */
	u32 cpu_addr_cells; /* #address-cells of its parent */
	u32 size_cells;		/* #size-cells of the PCI node */
	u32 record_cells;	/* the three added up */
};

/**
 * dt_pci_ranges_open() - start a walk over "ranges" or "dma-ranges"
 * @DeviceTreeBase: devicetree.resource
 * @node:           The host bridge's node
 * @propname:       "ranges" or "dma-ranges"
 * @it:             The walk, for dt_pci_ranges_next()
 *
 * Return: TRUE; FALSE when the node has no such property or its
 * #address-cells leaves no room for a PCI address.
 */
BOOL dt_pci_ranges_open(APTR DeviceTreeBase, APTR node, const char *propname, struct dt_pci_ranges *it);

/**
 * dt_pci_ranges_next() - the next record of a walk
 * @it: The walk
 * @r:  Receives the record
 *
 * Return: FALSE when there are no more records.
 */
BOOL dt_pci_ranges_next(struct dt_pci_ranges *it, struct dt_pci_range *r);

/**
 * dt_pci_pin_interrupt() - the GIC interrupt an interrupt pin is wired to
 * @DeviceTreeBase: devicetree.resource
 * @node:           The host bridge's node
 * @devfn:          Root-bus device the pin arrives from (device << 3 | function)
 * @pin:            1 = INTA .. 4 = INTD
 *
 * Looks (@devfn, @pin) up in the node's "interrupt-map", applying
 * "interrupt-map-mask" to both first, as the binding says.  Only a shared
 * peripheral interrupt of a GIC is understood as the parent interrupt.
 *
 * Return: the absolute GIC interrupt number (SPI + 32, as DT_GetInterrupt()
 * counts), or -1 when the map has no entry for the pin.
 */
s32 dt_pci_pin_interrupt(APTR DeviceTreeBase, APTR node, u32 devfn, u32 pin);

#endif /* _PCI_DT_H */
