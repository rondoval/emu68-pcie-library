/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * PCI devices in the device tree.
 *
 * The library finds PCI devices by scanning the buses, so most device trees
 * have no nodes for them.  Firmware that has assigned the addresses of the
 * devices can add such nodes.  This file reads the sizes of the BARs from them.
 *
 * The node of a device is a child of the node of the host bridge, or of the
 * PCI-to-PCI bridge that the device is behind.  Two properties are used, as
 * defined by the PCI bus binding to Open Firmware:
 *
 *   reg                 the first record has the device and function number;
 *                       then one record for each BAR, with its size
 *   assigned-addresses  one record for each BAR that has an address, with the
 *                       address and the size
 */

#ifndef _PCI_TREE_H
#define _PCI_TREE_H

#include <pci_types.h>

/**
 * pci_tree_find_node() - Find the device-tree node of a PCI device
 * @dev: Device
 *
 * Searches the children of the bridge's node for the device and function number.
 * The bus number in "reg" is ignored.
 *
 * Return: the node, or NULL if there is none
 */
APTR pci_tree_find_node(const struct pci_device *dev);

/**
 * pci_tree_read_sizes() - Get the sizes of all BARs of a device from the device tree
 * @dev:      Device
 * @node:     Node of the device, or NULL
 * @address:  Contents of the BAR registers, bars_num values
 * @response: Receives bars_num values: what each register would contain after
 *            writing all ones to it, or 0 if it is not a BAR
 *
 * Does not write to the device.  The information in the tree can be wrong or
 * outdated, so it is compared with the registers first: the addresses have to be
 * equal, and the address range of a BAR must not include addresses of another
 * device.
 *
 * Return: TRUE if the tree has the sizes of all BARs and matches the registers.
 * FALSE if not; then @response is undefined, and the caller has to determine the
 * sizes by writing to the BARs.
 */
BOOL pci_tree_read_sizes(struct pci_device *dev, APTR node, const u32 *address, u32 *response);

#endif /* _PCI_TREE_H */
