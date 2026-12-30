/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The windows of a PCI-to-PCI bridge.
 *
 * A window is a range of PCI addresses.  The bridge forwards accesses to these
 * addresses to the bus behind it, so the BARs of the devices there have to be in
 * a window.
 */

#ifndef _PCI_BRIDGE_H
#define _PCI_BRIDGE_H

#include <pci_types.h>

/**
 * enum pci_bridge_window_kind - The three windows of a bridge
 */
enum pci_bridge_window_kind
{
	PCI_BRIDGE_MEMORY,	 /* memory space */
	PCI_BRIDGE_PREFETCH, /* memory space, for prefetchable BARs; can be above 4 GiB */
	PCI_BRIDGE_IO,		 /* I/O space */
};

/**
 * struct pci_bridge_window - A range of PCI addresses
 */
struct pci_bridge_window
{
	pci_addr_t first; /* first address */
	pci_addr_t last;  /* last address, inclusive */
};

/**
 * pci_bridge_read_window() - Read a window from the registers of a bridge
 * @bridge: PCI-to-PCI bridge
 * @kind:   Window to read
 * @window: Receives the addresses; only valid if the result is TRUE
 *
 * The bridge only forwards accesses if PCI_COMMAND_MEMORY or PCI_COMMAND_IO is
 * also set in its command register.  This is not checked.
 *
 * Return: TRUE if the window is open, FALSE if it is closed or was never set
 */
BOOL pci_bridge_read_window(struct pci_device *bridge, enum pci_bridge_window_kind kind, struct pci_bridge_window *window);

#endif /* _PCI_BRIDGE_H */
