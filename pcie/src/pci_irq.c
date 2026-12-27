// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generic, controller-agnostic interrupt-vector management.  See pci_irq.h.
 *
 * Holds the choice of interrupt type and the type-agnostic dispatch over
 * dev->active.mode.  Per-type reservation and capability programming live in
 * pcie_msi.c / pcie_msix.c / pci_int.c.  pci_msg.c allocates the messages of
 * MSI and MSI-X and adds their servers; the controller's host bridge module
 * (pci_host.h) does that for the interrupt pins.
 */

#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <bits.h>
#include <errors.h>

#include <pci.h>
#include <pci_irq.h>
#include <pci_util.h>
#include <pci_host.h>
#include <pci_msg.h>

/* ---- allocation ---- */

s32 pci_irq_vectors_alloc(struct pci_device *dev, u32 min, u32 max, u32 flags)
{
	if (dev->active.mode)
		return -EBUSY;
	if (min < 1)
		min = 1;
	if (max > MSI_MAX_VECTORS)
		max = MSI_MAX_VECTORS;
	if (max < min)
		return -ERANGE;

	/* Best type first; the next one is tried when the one before it is not
	 * allowed or fails, and the last failure is the one reported. */
	u32 mode;
	s32 n = -ENODEV;
	if ((flags & PCI_IRQ_MSIX) && (n = pci_msix_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_MSIX;
	else if ((flags & PCI_IRQ_MSI) && (n = pci_msi_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_MSI;
	else if ((flags & PCI_IRQ_INTX) && (n = pci_intx_alloc(dev, min, max)) > 0)
		mode = PCI_IRQ_INTX;
	else
		return n;

	dev->active.mode = mode;
	dev->active.nvec = (u16)n;
	return n;
}

/* ---- servers ---- */

/*
 * Device-level vector gate: the MSI-X table entry or the MSI per-vector mask
 * bit (a PCIe write).  Opened when a server is added, closed when it is
 * removed; the runtime mask (pci_irq_vec_mask/unmask) works at the receiver.
 * MSI per-vector masking is optional: without mask bits the MSI gate does nothing.
 */
static void pci_irq_vec_close(struct pci_device *dev, u32 vec)
{
	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_entry_mask(dev, vec);
	else
		pci_msi_update_mask(dev, 0, BIT(vec));
}

static void pci_irq_vec_open(struct pci_device *dev, u32 vec)
{
	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_entry_unmask(dev, vec);
	else
		pci_msi_update_mask(dev, BIT(vec), 0);
}

s32 pci_irq_add_server(struct pci_device *dev, u32 vec, struct Interrupt *isr)
{
	struct pci_controller *pcie = pci_get_controller(dev->bus);

	if (vec >= dev->active.nvec)
		return -EINVAL;
	if (dev->active.servers[vec])
		return -EBUSY;

	/* The receiver gets the server before the device may raise the interrupt */
	const BOOL is_intx = dev->active.mode == PCI_IRQ_INTX;
	const LONG result = is_intx ? pci_host_add_int_server(pcie, dev->intx.source, isr)
								: pci_msg_add_server(pcie, &dev->active.messages[vec], isr);
	if (result != PCIHB_OK)
		return result == PCIHB_ERR_BUSY ? -EBUSY : -EIO;
	dev->active.servers[vec] = isr;

	if (is_intx)
		pci_intx(dev, TRUE); /* let the device assert its pin */
	else
		pci_irq_vec_open(dev, vec);
	return 0;
}

void pci_irq_rem_server(struct pci_device *dev, u32 vec, struct Interrupt *isr)
{
	struct pci_controller *pcie = pci_get_controller(dev->bus);

	if (vec >= dev->active.nvec || dev->active.servers[vec] != isr)
		return;

	/* Quiet the device before its server goes */
	if (dev->active.mode == PCI_IRQ_INTX)
	{
		pci_intx(dev, FALSE);
		pci_host_rem_int_server(pcie, dev->intx.source, isr);
	}
	else
	{
		pci_irq_vec_close(dev, vec);
		pci_msg_rem_server(pcie, &dev->active.messages[vec], isr);
	}
	dev->active.servers[vec] = NULL;
}

/* ---- teardown ---- */

void pci_irq_vectors_free(struct pci_device *dev)
{
	/* Detach what is still attached, so there is one teardown path */
	for (u32 v = 0; v < dev->active.nvec; v++)
	{
		struct Interrupt *server = dev->active.servers[v];
		if (server)
			pci_irq_rem_server(dev, v, server);
	}

	if (dev->active.mode == PCI_IRQ_MSIX)
		pci_msix_shutdown(dev);
	else if (dev->active.mode == PCI_IRQ_MSI)
		pci_msi_shutdown(dev);

	if (dev->active.mode != PCI_IRQ_INTX)
		pci_msg_free(pci_get_controller(dev->bus), dev->active.messages, dev->active.nvec);

	dev->active.mode = 0;
	dev->active.nvec = 0;
}

/* ---- runtime mask ---- */

/*
 * Implements MaskIntVector() and UnmaskIntVector().
 *
 * MSI and MSI-X are masked where the message is received (pci_msg_set_mask()).
 * That needs no PCIe transaction, may be done from an interrupt server, and
 * works for MSI devices without per-vector mask bits.  A message that arrives
 * while masked stays pending and fires on unmask.
 *
 * INTx is masked at the device, with the INTX_DISABLE bit of its command
 * register.  Other devices on a shared line are not affected, so the bit can be
 * set without checking which of them raised the interrupt.  This is a
 * config-space access: task context only.
 */
static BOOL pci_irq_vec_set_mask(struct pci_device *dev, u32 vec, BOOL masked)
{
	if (vec >= dev->active.nvec)
		return FALSE;

	if (dev->active.mode == PCI_IRQ_INTX)
		pci_intx(dev, !masked);
	else
		pci_msg_set_mask(pci_get_controller(dev->bus), &dev->active.messages[vec], masked);
	return TRUE;
}

BOOL pci_irq_vec_mask(struct pci_device *dev, u32 vec)
{
	return pci_irq_vec_set_mask(dev, vec, TRUE);
}

BOOL pci_irq_vec_unmask(struct pci_device *dev, u32 vec)
{
	return pci_irq_vec_set_mask(dev, vec, FALSE);
}
