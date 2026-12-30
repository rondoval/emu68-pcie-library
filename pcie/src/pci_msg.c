// SPDX-License-Identifier: GPL-2.0-only
/*
 * The message interrupts of a controller's devices, from the host bridge's own
 * slots or from an interrupt controller of interrupt.library.  See pci_msg.h.
 */
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#include <clib/interrupt_protos.h>
#else
#include <proto/exec.h>
#include <proto/interrupt.h>
#endif

#include <libraries/interrupt.h>

#include <bits.h>
#include <debug.h>
#include <devtree.h>
#include <pci.h>
#include <pci_host.h>
#include <pci_msg.h>

/* ---- the selection ---- */

/* Return TRUE if the bridge forwards a write to PCI address @address to hb_MsgBlock. */
static BOOL msg_is_forwarded(const struct PCIHostBridge *bridge, u64 address)
{
	const u64 start = pci_window_u64(bridge->hb_MsgWindow->pw_BusAddr);

	return address >= start && address - start < pci_window_u64(bridge->hb_MsgWindow->pw_Size);
}

/*
 * Check whether hb_MsgBlock can be used.  The address of its messages is only
 * known from a message, so one is allocated and freed again.
 *
 * @InterruptBase is NULL if interrupt.library did not open.
 * Return: NULL if the block can be used, otherwise the reason, for the log.
 */
static const char *msg_block_fault(const struct PCIHostBridge *bridge, struct Library *InterruptBase)
{
	if (InterruptBase == NULL)
		return "there is no " INTERRUPTNAME;

	struct InterruptMessage probe;
	const LONG error = AllocInterruptMessages(bridge->hb_MsgBlock, 1, 0, &probe);

	if (error == INTERR_NO_CONTROLLER)
		return INTERRUPTNAME " has no driver for it";
	if (error != INTERR_OK)
		return "its driver allocates no message";

	FreeInterruptMessages(&probe, 1);
	if (!msg_is_forwarded(bridge, (u64)probe.im_AddressHigh << 32 | probe.im_AddressLow))
		return "the bridge does not forward writes to its message address";
	return NULL;
}

void pci_msg_choose(struct pci_controller *pcie, APTR DeviceTreeBase)
{
	struct ExecBase *SysBase = pcie->sysBase;
	const struct PCIHostBridge *bridge = &pcie->bridge;

	pcie->msg_receiver = (const char *)bridge->hb_Name;
	pcie->slot_count = bridge->hb_MsgSlots < MSI_MAX_VECTORS ? bridge->hb_MsgSlots : MSI_MAX_VECTORS;
	if (bridge->hb_MsgBlock == NULL)
		return;

	const char *block_name = (const char *)DT_GetKeyName(bridge->hb_MsgBlock);
	struct Library *InterruptBase = OpenLibrary((CONST_STRPTR)INTERRUPTNAME, INTERRUPT_VERSION);
	const char *fault = msg_block_fault(bridge, InterruptBase);

	if (fault != NULL)
	{
		Kprintf("[pcie] %s: cannot use %s for message interrupts: %s. Using the bridge's %ld slots\n", bridge->hb_Name,
				block_name, fault, pcie->slot_count);
		if (InterruptBase != NULL)
			CloseLibrary(InterruptBase);
		return;
	}

	pcie->interrupt_base = InterruptBase;
	pcie->msg_receiver = block_name;
	Kprintf("[pcie] %s: message interrupts are received by %s\n", bridge->hb_Name, block_name);
}

void pci_msg_release(struct pci_controller *pcie)
{
	struct ExecBase *SysBase = pcie->sysBase;

	if (pcie->interrupt_base != NULL)
		CloseLibrary(pcie->interrupt_base);
	pcie->interrupt_base = NULL;
}

/* ---- the bridge's own slots ---- */

/* Describe the message of @slot: all slots have one address, and consecutive values. */
static void slot_message(const struct PCIHostBridge *bridge, u32 slot, struct InterruptMessage *message)
{
	message->im_Number = slot;
	message->im_Flags = 0;
	message->im_AddressHigh = bridge->hb_MsgAddress[0];
	message->im_AddressLow = bridge->hb_MsgAddress[1];
	message->im_Data = (u16)(bridge->hb_MsgData + slot);
}

/* pci_msg_alloc_any() for the bridge's slots */
static u32 slots_alloc_any(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages)
{
	u32 count = 0;

	for (u32 slot = 0; slot < pcie->slot_count && count < n; slot++)
	{
		if (pcie->slots_used & BIT(slot))
			continue;
		pcie->slots_used |= BIT(slot);
		slot_message(&pcie->bridge, slot, &messages[count++]);
	}
	return count;
}

/* pci_msg_alloc_block() for the bridge's slots */
static BOOL slots_alloc_block(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages)
{
	const u32 block = n < 32 ? BIT(n) - 1u : 0xffffffffu; /* a shift by 32 is undefined in C */

	for (u32 first = 0; first + n <= pcie->slot_count; first += n)
	{
		if (pcie->slots_used & (block << first))
			continue;
		pcie->slots_used |= block << first;
		for (u32 i = 0; i < n; i++)
			slot_message(&pcie->bridge, first + i, &messages[i]);
		return TRUE;
	}
	return FALSE;
}

/* ---- the calls: interrupt.library if pci_msg_choose() selected a block, else the bridge ---- */

u32 pci_msg_alloc_any(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase == NULL)
		return slots_alloc_any(pcie, n, messages);

	/* The call allocates all @n messages or none, and does not tell how many are free: retry with fewer */
	while (n > 0 && AllocInterruptMessages(pcie->bridge.hb_MsgBlock, n, 0, messages) != INTERR_OK)
		n--;
	return n;
}

BOOL pci_msg_alloc_block(struct pci_controller *pcie, u32 n, struct InterruptMessage *messages)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase == NULL)
		return slots_alloc_block(pcie, n, messages);
	return AllocInterruptMessages(pcie->bridge.hb_MsgBlock, n, INTMF_BLOCK, messages) == INTERR_OK;
}

void pci_msg_free(struct pci_controller *pcie, const struct InterruptMessage *messages, u32 n)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase != NULL)
	{
		if (n > 0)
			FreeInterruptMessages(messages, n);
		return;
	}
	for (u32 i = 0; i < n; i++)
		pcie->slots_used &= ~BIT(messages[i].im_Number);
}

LONG pci_msg_add_server(struct pci_controller *pcie, const struct InterruptMessage *message, struct Interrupt *isr)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase == NULL)
		return pci_host_add_int_server(pcie, PCIHB_INT_MSG(message->im_Number), isr);

	/*
	 * INTF_UNCHECKED: interrupt.library disables a line if its servers keep
	 * returning "not my interrupt".  A message belongs to one device, so
	 * pcie.library has never required a correct return value from its server.
	 * Without the flag a driver that returns the wrong one would lose its
	 * interrupt.
	 */
	const LONG error = AddInterruptServer(message->im_Number, message->im_Flags | INTF_UNCHECKED, isr);
	if (error == INTERR_OK)
		return PCIHB_OK;

	Kprintf("[pcie] %s: cannot add a server to interrupt %lu: error %ld\n", pcie->bridge.hb_Name, message->im_Number, error);
	return PCIHB_ERR_FAIL;
}

void pci_msg_rem_server(struct pci_controller *pcie, const struct InterruptMessage *message, struct Interrupt *isr)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase == NULL)
		pci_host_rem_int_server(pcie, PCIHB_INT_MSG(message->im_Number), isr);
	else
		RemInterruptServer(message->im_Number, isr);
}

void pci_msg_set_mask(struct pci_controller *pcie, const struct InterruptMessage *message, BOOL masked)
{
	struct Library *InterruptBase = pcie->interrupt_base;

	if (InterruptBase == NULL)
		pci_host_set_int_mask(pcie, PCIHB_INT_MSG(message->im_Number), masked);
	else if (masked)
		DisableInterrupt(message->im_Number);
	else
		EnableInterrupt(message->im_Number);
}
