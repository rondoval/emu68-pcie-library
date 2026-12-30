/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Devices the firmware has set up, behind a host bridge with
 * PCIHBF_KEEP_SETUP (libraries/pcihostbridge.h).
 */

#ifndef _PCI_KEEP_H
#define _PCI_KEEP_H

#include <pci_types.h>

/**
 * pci_keep_device() - Take over a device as the firmware left it
 * @dev: Device to read
 *
 * What pciauto_config_device() is for a bus the library sets up itself.  Reads
 * the addresses and sizes of the BARs, and for a PCI-to-PCI bridge scans the
 * bus behind it.
 *
 * Return: the highest bus number behind the device, or its own bus; -ve on error
 */
s32 pci_keep_device(struct pci_device *dev);

#endif /* _PCI_KEEP_H */
