/* SPDX-License-Identifier: MPL-2.0 OR GPL-2.0+ */
/*
 * pcie.library's public constants.  proto/pcie.h includes this header.
 */

#ifndef LIBRARIES_PCIE_H
#define LIBRARIES_PCIE_H

/*
 * pci_bus() returns this while a PCI Express bus is up, and 0 otherwise.  It
 * is one of the bus flags of openpci.library's pci_bus(), for programs written
 * for that library.  A program that has opened pcie.library needs no more than
 * "non-zero".  (Before 3.0 the flag was called BCM2711PCIeBus, after the first
 * SoC the library ran on; libraries/openpci.h keeps that name for old sources.)
 */
#define EmuPCIeBus 0x80

/*
 * Interrupt types: the flags AllocIntVectors() takes and the value
 * GetIntVectorType() returns.  A type is attempted only when its bit is set,
 * in priority order MSI-X -> MSI -> INTx.  Omit a bit to forbid that type
 * (e.g. drop PCI_IRQ_MSIX to disable MSI-X).
 */
#define PCI_IRQ_INTX      (1UL << 0) /* legacy INTx pin */
#define PCI_IRQ_MSI       (1UL << 1) /* message-signalled interrupts */
#define PCI_IRQ_MSIX      (1UL << 2) /* extended message-signalled interrupts */
#define PCI_IRQ_ALL_TYPES (PCI_IRQ_INTX | PCI_IRQ_MSI | PCI_IRQ_MSIX)

#endif /* LIBRARIES_PCIE_H */
