// SPDX-License-Identifier: GPL-2.0-only
/*
 * Taking over a PCI bus the firmware has set up (PCIHBF_KEEP_SETUP).
 *
 * pci_auto.c gives out bus numbers, bridge windows and BAR addresses.  This
 * file reads those that are there, and gives out none: a BAR without a usable
 * address stays without, and a bus without a number is not scanned.
 *
 * Little is written:
 *
 *   - Each BAR gets all ones and then its old value again, because that is the
 *     only way to learn its size.  As in Linux (__pci_size_bars), the device
 *     decodes no address meanwhile.
 *   - Message interrupts are switched off until a driver asks for them.
 *   - Decoding is switched on for a device whose BARs all have an address, as
 *     drivers expect it to be.  A bridge also gets the bus master bit, without
 *     which no DMA passes it.  The devices' own is left to pci_set_master().
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */
#include <proto/exec.h>
#endif

#include <pci.h>
#include <debug.h>
#include <pci_bar.h>
#include <pci_host.h>
#include <pci_io.h>
#include <pci_irq.h>
#include <pci_keep.h>
#include <pci_probe.h>
#include <pci_util.h>

#define BARS_MAX (sizeof(((struct pci_device *)0)->bars) / sizeof(struct pci_bar_info))
#define BUS_NUMBER_MAX 255u /* what PCI_BDF() has room for */
#define DECODE_MASK (PCI_COMMAND_IO | PCI_COMMAND_MEMORY)

/**
 * pci_size_bars() - Read the BARs, and what they read after all ones were written
 * @dev:      Device
 * @command:  Its command register
 * @address:  Receives the registers as they are
 * @response: Receives what they read when sized
 *
 * The device may be in use, a display for example, so nothing else runs while
 * it does not answer.  A host bridge keeps answering, as in Linux
 * (mmio_always_on): with some, the RAM is behind the same switch.
 */
static void pci_size_bars(struct pci_device *dev, u32 command, u32 *address, u32 *response)
{
	struct ExecBase *SysBase = dev->bus->sysBase;
	const BOOL pause = (command & DECODE_MASK) != 0 && (dev->class >> 8) != PCI_CLASS_BRIDGE_HOST;

	Disable();
	if (pause)
		pci_write_config16(dev, PCI_COMMAND, command & ~DECODE_MASK);
	for (u32 i = 0; i < dev->bars_num; i++)
	{
		const u32 offset = PCI_BASE_ADDRESS_0 + i * 4;

		pci_read_config32(dev, offset, &address[i]);
		pci_write_config32(dev, offset, 0xffffffff);
		pci_read_config32(dev, offset, &response[i]);
		pci_write_config32(dev, offset, address[i]);
	}
	if (pause)
		pci_write_config16(dev, PCI_COMMAND, command);
	Enable();
}

/**
 * pci_describe_bar() - Make a BAR's description from its registers
 * @dev:      Device
 * @index:    Number of the BAR, which exists
 * @address:  The device's BAR registers
 * @response: What they read when sized
 * @bar:      Filled in; present is FALSE if the address is in no window of the
 *            host bridge
 */
static void pci_describe_bar(struct pci_device *dev, u32 index, const u32 *address, const u32 *response,
							 struct pci_bar_info *bar)
{
	const BOOL io = (response[index] & PCI_BASE_ADDRESS_SPACE) != 0;
	const BOOL is64 = !io && index + 1 < dev->bars_num &&
					  (response[index] & PCI_BASE_ADDRESS_MEM_TYPE_MASK) == PCI_BASE_ADDRESS_MEM_TYPE_64;
	const u64 flag_bits = io ? ~PCI_BASE_ADDRESS_IO_MASK : ~PCI_BASE_ADDRESS_MEM_MASK;
	u64 raw = response[index];
	u64 bus = address[index];

	if (is64)
	{
		raw |= (u64)response[index + 1] << 32;
		bus |= (u64)address[index + 1] << 32;
	}

	/* The size is the lowest address bit that can be written.  An I/O BAR may
	 * lack the upper 16 bits, so inverting the response would not do. */
	const u64 writable = raw & ~flag_bits;

	bar->type = io ? PCI_REGION_IO : PCI_REGION_MEM;
	bar->is64 = is64;
	bar->bus_addr = bus & ~flag_bits;
	bar->size = writable & (~writable + 1u);
	bar->bar_response = raw;
	bar->present = bar->bus_addr != 0 && pci_bus_in_window(dev, bar->bus_addr, bar->size, bar->type);
	bar->virt_addr = !bar->present || io ? NULL
		: pci_bus_to_virt(dev, bar->bus_addr, bar->size, PCI_REGION_TYPE | PCI_REGION_SYS_MEMORY, PCI_REGION_MEM);
}

/* The PCI_COMMAND_* bit that has the device decode @bar. */
static u32 pci_bar_decode_bit(const struct pci_bar_info *bar)
{
	return bar->type == PCI_REGION_IO ? PCI_COMMAND_IO : PCI_COMMAND_MEMORY;
}

/**
 * pci_window_is_open() - Tell whether a bridge's window registers let anything through
 * @base:        The register with the window's first address, without its type bits
 * @upper_base:  The register with the bits above those, 0 if there is none
 * @limit:       The same for its last address
 * @upper_limit: The same
 *
 * A closed window has its base above its limit.  Both are 0 in one nobody has
 * set, which would forward the addresses from 0 on.
 */
static BOOL pci_window_is_open(u32 base, u32 upper_base, u32 limit, u32 upper_limit)
{
	const u64 first = ((u64)upper_base << 32) | base;
	const u64 last = ((u64)upper_limit << 32) | limit;

	return first != 0 && first <= last;
}

/**
 * pci_bridge_decode_bits() - Work out what a PCI-to-PCI bridge has to decode to forward
 * @dev: Bridge
 *
 * Return: PCI_COMMAND_IO and PCI_COMMAND_MEMORY, for the spaces with an open window
 */
static u32 pci_bridge_decode_bits(struct pci_device *dev)
{
	u32 bits = 0;
	u16 base, limit;
	u32 upper_base = 0, upper_limit = 0;

	pci_read_config16(dev, PCI_MEMORY_BASE, &base);
	pci_read_config16(dev, PCI_MEMORY_LIMIT, &limit);
	if (pci_window_is_open(base & PCI_MEMORY_RANGE_MASK, 0, limit & PCI_MEMORY_RANGE_MASK, 0))
		bits |= PCI_COMMAND_MEMORY;

	pci_read_config16(dev, PCI_PREF_MEMORY_BASE, &base);
	pci_read_config16(dev, PCI_PREF_MEMORY_LIMIT, &limit);
	if ((base & PCI_PREF_RANGE_TYPE_MASK) == PCI_PREF_RANGE_TYPE_64)
	{
		pci_read_config32(dev, PCI_PREF_BASE_UPPER32, &upper_base);
		pci_read_config32(dev, PCI_PREF_LIMIT_UPPER32, &upper_limit);
	}
	if (pci_window_is_open(base & PCI_PREF_RANGE_MASK, upper_base, limit & PCI_PREF_RANGE_MASK, upper_limit))
		bits |= PCI_COMMAND_MEMORY;

	u8 io_base, io_limit;
	u16 io_upper_base = 0, io_upper_limit = 0;

	pci_read_config8(dev, PCI_IO_BASE, &io_base);
	pci_read_config8(dev, PCI_IO_LIMIT, &io_limit);
	if ((io_base & PCI_IO_RANGE_TYPE_MASK) == PCI_IO_RANGE_TYPE_32)
	{
		pci_read_config16(dev, PCI_IO_BASE_UPPER16, &io_upper_base);
		pci_read_config16(dev, PCI_IO_LIMIT_UPPER16, &io_upper_limit);
	}
	if (pci_window_is_open(io_base & PCI_IO_RANGE_MASK, io_upper_base, io_limit & PCI_IO_RANGE_MASK, io_upper_limit))
		bits |= PCI_COMMAND_IO;
	return bits;
}

/**
 * pci_keep_bars() - Read a device's BARs, and have it decode them
 * @dev: Device
 *
 * A device decodes all its BARs of one space or none.  With an address missing
 * the firmware's choice stays: switched on, the device would also answer
 * wherever the BAR without an address points.
 */
static void pci_keep_bars(struct pci_device *dev)
{
	u32 address[BARS_MAX], response[BARS_MAX];
	u32 usable = 0, unusable = 0; /* PCI_COMMAND_* of the BARs with and without an address */
	u16 command;

	pci_read_config16(dev, PCI_COMMAND, &command);
	if (dev->bars_num != 0)
		pci_size_bars(dev, command, address, response);

	for (u32 i = 0; i < dev->bars_num; i++)
	{
		struct pci_bar_info bar;

		if (response[i] == 0 || response[i] == 0xffffffff) /* there is none */
			continue;
		pci_describe_bar(dev, i, address, response, &bar);
		if (bar.present)
		{
			usable |= pci_bar_decode_bit(&bar);
			dev->bars[i] = bar;
		}
		else
		{
			unusable |= pci_bar_decode_bit(&bar);
			Kprintf("[pcie] %s: %s: BAR %ld has no usable address (0x%lx%08lx)\n", __func__, dev->name, i,
					u64_hi32(bar.bus_addr), u64_lo32(bar.bus_addr));
		}
		if (bar.is64)
			i++;
	}

	u32 needed = usable;
	if (dev->header_type == PCI_HEADER_TYPE_BRIDGE)
		needed |= pci_bridge_decode_bits(dev) | PCI_COMMAND_MASTER;

	/* Bits are only ever added, and none for a space with an unusable BAR */
	const u32 new_command = command | (needed & ~unusable);
	if (new_command != command)
		pci_write_config16(dev, PCI_COMMAND, new_command);

	/* Nothing answers at a BAR that is not decoded */
	for (u32 i = 0; i < dev->bars_num; i++)
	{
		if (!dev->bars[i].present || (new_command & pci_bar_decode_bit(&dev->bars[i])) != 0)
			continue;
		dev->bars[i].present = FALSE;
		Kprintf("[pcie] %s: %s: BAR %ld is not used, decoding stays off because of another BAR\n", __func__,
				dev->name, i);
	}
}

/**
 * pci_bridge_forwards_memory() - Tell whether the 68k reaches the memory behind a bridge
 * @dev: PCI-to-PCI bridge, after pci_keep_bars()
 *
 * Only an unusable BAR of the bridge itself can have kept its decoding off.
 * Switched on, the bridge could take the DMA of the devices behind it for
 * accesses to that BAR.
 *
 * Return: FALSE if the bridge has an open memory window but does not decode it
 */
static BOOL pci_bridge_forwards_memory(struct pci_device *dev)
{
	u16 command;

	pci_read_config16(dev, PCI_COMMAND, &command);
	return (pci_bridge_decode_bits(dev) & ~(u32)command & PCI_COMMAND_MEMORY) == 0;
}

/**
 * pci_read_secondary_bus() - Read and check the number of the bus behind a bridge
 * @dev: PCI-to-PCI bridge
 *
 * The conditions are Linux's (pci_scan_bridge_extend), which takes 0 for the
 * primary bus because some bridges have it wired so.
 *
 * Return: the library's number; 0, which no such bus has, if the firmware has
 * not set the bridge up or the numbers make no sense
 */
static u32 pci_read_secondary_bus(struct pci_device *dev)
{
	struct pci_controller *ctlr = pci_get_controller(dev->bus);
	const u32 parent = pci_host_bus(ctlr, dev->bus->bus_number);
	struct pci_bus *other;
	u8 primary, secondary, subordinate;

	pci_read_config8(dev, PCI_PRIMARY_BUS, &primary);
	pci_read_config8(dev, PCI_SECONDARY_BUS, &secondary);
	pci_read_config8(dev, PCI_SUBORDINATE_BUS, &subordinate);

	const u32 number = pci_library_bus(ctlr, secondary);
	if ((primary != parent && primary != 0) || secondary <= parent || secondary > subordinate ||
		secondary > ctlr->bridge.hb_LastBus || number > BUS_NUMBER_MAX || pci_get_bus(ctlr, number, &other) == 0)
	{
		Kprintf("[pcie] %s: %s: skipping what is behind this bridge, its bus numbers are %ld, %ld, %ld\n", __func__,
				dev->name, (ULONG)primary, (ULONG)secondary, (ULONG)subordinate);
		return 0;
	}
	return number;
}

s32 pci_keep_device(struct pci_device *dev)
{
	pci_keep_bars(dev);
	pci_assign_irq(dev);
	pci_msi_init(dev);
	pci_msix_init(dev);

	if (dev->header_type != PCI_HEADER_TYPE_BRIDGE)
		return (s32)dev->bus->bus_number;

	if (!pci_bridge_forwards_memory(dev))
	{
		Kprintf("[pcie] %s: %s: skipping what is behind this bridge, it does not forward memory accesses\n", __func__,
				dev->name);
		return (s32)dev->bus->bus_number;
	}

	const u32 number = pci_read_secondary_bus(dev);
	if (number == 0)
		return (s32)dev->bus->bus_number;

	struct pci_bus *bus;
	s32 err = pci_create_bus(&bus, dev->bus, dev, pci_get_controller(dev->bus));
	if (err < 0)
		return err;
	bus->bus_number = number;
	err = pci_probe_bus(bus);
	return err < 0 ? err : (s32)bus->bus_number_last_sub;
}
