// SPDX-License-Identifier: GPL-2.0-only
/*
 * PCIe Advanced Error Reporting: errors left from before the library started
 * (see pci_aer.h).
 */
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <pci.h>
#include <bits.h>
#include <debug.h>
#include <pci_aer.h>
#include <pci_capability.h>
#include <pci_io.h>
#include <pci_util.h>

/* The Header Log holds the failed packet's header as this many doublewords */
#define PCI_ERR_HEADER_LOG_DWORDS 4
#define PCI_ERR_HEADER_LOG_STRIDE 4

#ifdef DEBUG
/* Longest name below, with its terminator */
#define AER_NAME_SIZE 24

/* Uncorrectable Error Status bits (PCIe Base 6.0, 7.8.4.2) by bit number, as
 * the First Error Pointer gives it; an array of arrays, not of pointers, so
 * the table stays in read-only memory in a ROM build. */
static const char uncorrectable_names[][AER_NAME_SIZE] = {
	[4] = "data link protocol",
	[5] = "surprise down",
	[12] = "poisoned TLP",
	[13] = "flow control protocol",
	[14] = "completion timeout",
	[15] = "completer abort",
	[16] = "unexpected completion",
	[17] = "receiver overflow",
	[18] = "malformed TLP",
	[19] = "ECRC",
	[20] = "unsupported request",
	[21] = "ACS violation",
};

/**
 * aer_uncorrectable_name() - Name of an Uncorrectable Error Status bit
 *
 * @bit: Bit number, as the First Error Pointer gives it
 * Return: The error's name, or "other" for a bit without one here
 */
static const char *aer_uncorrectable_name(u32 bit)
{
	if (bit < ARRAY_SIZE(uncorrectable_names) && uncorrectable_names[bit][0])
		return uncorrectable_names[bit];
	return "other";
}

/**
 * pci_aer_log() - Log the errors of one device's AER capability
 *
 * The First Error Pointer and the Header Log describe an uncorrectable error
 * only, so they are logged only when one is set.
 *
 * @dev:           Device the errors belong to
 * @aer:           Config-space offset of its AER capability
 * @uncorrectable: Its Uncorrectable Error Status
 * @correctable:   Its Correctable Error Status
 */
static void pci_aer_log(struct pci_device *dev, u32 aer, u32 uncorrectable, u32 correctable)
{
	const pci_dev_t bdf = pci_get_bdf(dev);

	if (!uncorrectable)
	{
		Kprintf("[pcie] %02lx:%02lx.%lx: errors from before this start: correctable %08lx\n",
				(ULONG)PCI_BUS(bdf), (ULONG)PCI_DEV(bdf), (ULONG)PCI_FUNC(bdf), (ULONG)correctable);
		return;
	}

	u32 capabilities = 0;
	u32 header[PCI_ERR_HEADER_LOG_DWORDS] = {0};
	pci_read_config32(dev, aer + PCI_ERR_CAP, &capabilities);
	for (u32 i = 0; i < PCI_ERR_HEADER_LOG_DWORDS; i++)
		pci_read_config32(dev, aer + PCI_ERR_HEADER_LOG + i * PCI_ERR_HEADER_LOG_STRIDE, &header[i]);

	Kprintf("[pcie] %02lx:%02lx.%lx: errors from before this start: uncorrectable %08lx (first: %s), "
			"correctable %08lx; header of the first failed packet %08lx %08lx %08lx %08lx\n",
			(ULONG)PCI_BUS(bdf), (ULONG)PCI_DEV(bdf), (ULONG)PCI_FUNC(bdf), (ULONG)uncorrectable,
			aer_uncorrectable_name(PCI_ERR_CAP_FEP(capabilities)), (ULONG)correctable,
			(ULONG)header[0], (ULONG)header[1], (ULONG)header[2], (ULONG)header[3]);
}
#else
#define pci_aer_log(dev, aer, uncorrectable, correctable) ((void)0)
#endif /* DEBUG */

void pci_aer_report_stale(struct pci_device *dev)
{
	const u32 aer = pci_find_ext_capability(dev, PCI_EXT_CAP_ID_ERR);
	if (!aer)
		return;

	u32 uncorrectable = 0;
	u32 correctable = 0;
	pci_read_config32(dev, aer + PCI_ERR_UNCOR_STATUS, &uncorrectable);
	pci_read_config32(dev, aer + PCI_ERR_COR_STATUS, &correctable);
	if (!uncorrectable && !correctable)
		return;

	pci_aer_log(dev, aer, uncorrectable, correctable);

	/* Write-1-to-clear: writing back what was read clears exactly those bits */
	pci_write_config32(dev, aer + PCI_ERR_UNCOR_STATUS, uncorrectable);
	pci_write_config32(dev, aer + PCI_ERR_COR_STATUS, correctable);
}
