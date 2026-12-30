/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * PCI address translation.
 *
 * Two kinds of address meet here: the PCI bus address (what a BAR holds and
 * what a device puts on the bus for DMA) and the 68k address (what a driver's
 * pointer holds).  Both functions look the address up in the controller's
 * regions: the host bridge's outbound windows, where device BARs live, and the
 * Fast RAM a device can reach through the bridge's inbound windows
 * (PCI_REGION_SYS_MEMORY).  The ARM physical address behind a window is not
 * needed for either direction.
 */

#ifndef _PCI_BAR_H
#define _PCI_BAR_H

#include <pci_types.h>
#include <libraries/pci_constants.h>

/**
 * pci_bus_to_virt() - Convert a PCI bus address to a 68k address
 *
 * Finds the region whose flags match and that holds all of @bus_addr ..
 * @bus_addr + @len, and returns the 68k address of @bus_addr in it.
 *
 * @dev:      Device whose controller owns the regions
 * @bus_addr: PCI bus address to translate
 * @len:      Length of the access in bytes; it must fit in one region
 * @mask:     Region flag bits to compare (e.g. PCI_REGION_TYPE)
 * @flags:    Value those bits must have (e.g. PCI_REGION_MEM)
 * Return:    68k pointer, or NULL when no region matches or the matching
 *            region is not mapped for the 68k (an I/O window)
 */
void *pci_bus_to_virt(struct pci_device *dev, pci_addr_t bus_addr,
					  size_t len, u32 mask, u32 flags);

/**
 * pci_bus_in_window() - Tell whether a BAR's addresses are in a window of the host bridge
 *
 * @dev:      Device whose controller owns the windows
 * @bus_addr: The BAR's PCI bus address
 * @len:      Its size in bytes; it must fit in one window
 * @type:     PCI_REGION_MEM or PCI_REGION_IO
 * Return:    TRUE if so, even if the window is not mapped for the 68k
 */
BOOL pci_bus_in_window(struct pci_device *dev, pci_addr_t bus_addr, size_t len, u32 type);

/**
 * pci_virt_to_bus() - Convert a 68k address to a PCI bus address
 *
 * The reverse of pci_bus_to_virt(): finds the region whose flags match and
 * whose 68k mapping holds all of @virt_addr .. @virt_addr + @len.
 *
 * @dev:       Device whose controller owns the regions
 * @virt_addr: 68k address to translate
 * @len:       Length of the access in bytes; it must fit in one region
 * @mask:      Region flag bits to compare
 * @flags:     Value those bits must have
 * Return:     PCI bus address, or 0 when no region matches
 */
pci_addr_t pci_virt_to_bus(struct pci_device *dev, void *virt_addr,
							size_t len, u32 mask, u32 flags);

#endif /* _PCI_BAR_H */
