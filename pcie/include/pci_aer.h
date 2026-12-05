/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * PCIe Advanced Error Reporting (AER): the errors a device recorded before the
 * library started.
 *
 * AER status bits are sticky: they survive the controller's reset and PERST#,
 * so after a restart they still show what went wrong in an earlier run, and a
 * new error of the same kind is no longer recorded in the header log.  The
 * library logs them once at start, with the header of the first packet that
 * failed, and clears them; from then on they hold this run's errors only.
 */

#ifndef _PCI_AER_H
#define _PCI_AER_H

#include <pci_types.h>

/**
 * pci_aer_report_stale() - Log and clear the AER errors a device still holds
 *
 * Reads the Uncorrectable and Correctable Error Status of @dev's AER
 * capability, logs any error set there (debug builds only) together with the
 * First Error Pointer and the Header Log, and clears exactly the bits it read.
 *
 * @dev: Device to check; one without an AER capability is left alone
 */
void pci_aer_report_stale(struct pci_device *dev);

#endif /* _PCI_AER_H */
