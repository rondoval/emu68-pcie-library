// SPDX-License-Identifier: GPL-2.0-only
/*
 * firmware2712.c - bcm2712-pcie.hostbridge for the test of PCIHBF_KEEP_SETUP on
 * a Raspberry Pi 5 (tests/README.md).
 *
 * The Pi has no firmware that sets the slot's device up for the OS, so this
 * module plays it: once the real module's code has the link up, it gives the
 * buses and the device's first BAR numbers and addresses that pcie.library
 * itself never chooses, and reports the flag.  What lspci shows afterwards is
 * then either what was kept or what was assigned anew.
 *
 * It is the real module but for that, and takes its name: it goes to LIBS: in
 * its place.
 */

#include <brcmstb.h>
#include <iomem.h>
#include <libraries/pci_constants.h>

/* pcie.library calls the device's bus 1, and places the first BAR at the start of the window */
#define FIRMWARE_BUS 3u
#define FIRMWARE_LAST_BUS 5u
#define FIRMWARE_WINDOW_OFFSET 0x08000000u /* of the root port's window in the bridge's; whole MiB */
#define FIRMWARE_BAR_OFFSET 0x00040000u    /* of the BAR in that; a multiple of its size */

#define WINDOW_REGISTER(address) (((address) >> 16) & 0xfff0u)
#define WINDOW_CLOSED 0x0000fff0u /* base above limit */
#define IO_WINDOW_CLOSED 0x00f0u

/**
 * firmware_set_up_root_port() - Give the root port its bus numbers and its memory window.
 * @port: its configuration space.
 * @window: where on the PCI bus the window is; it gets the smallest there is, 1 MiB.
 *
 * It does not get the bus master bit, without which no DMA works: that is for pcie.library to see to.
 */
static void firmware_set_up_root_port(u8 *port, u32 window)
{
	mmio_write8(0, port + PCI_PRIMARY_BUS);
	mmio_write8(FIRMWARE_BUS, port + PCI_SECONDARY_BUS);
	mmio_write8(FIRMWARE_LAST_BUS, port + PCI_SUBORDINATE_BUS);
	mmio_write32(WINDOW_REGISTER(window) << 16 | WINDOW_REGISTER(window), port + PCI_MEMORY_BASE);
	mmio_write32(WINDOW_CLOSED, port + PCI_PREF_MEMORY_BASE);
	mmio_write16(IO_WINDOW_CLOSED, port + PCI_IO_BASE);
	mmio_write16(PCI_COMMAND_MEMORY, port + PCI_COMMAND);
}

/**
 * firmware_attach() - brcm_pcie_attach(), and then what a firmware does.
 * @SysBase: Exec.
 * @node: the bridge's node.
 *
 * Return: the bridge, without the flag if there is no device; NULL if it is not this module's.
 */
static struct brcm_pcie *firmware_attach(struct ExecBase *SysBase, APTR node)
{
	struct brcm_pcie *pcie = brcm_pcie_attach(SysBase, node);

	if (pcie == NULL || !brcm_pcie_link_up(pcie))
		return pcie;

	const u32 window = (u32)brcm_window_u64(pcie->outbound[0].pw_BusAddr) + FIRMWARE_WINDOW_OFFSET;
	firmware_set_up_root_port(brcm_pcie_map_config(pcie, 0, 0), window);

	u8 *device = brcm_pcie_map_config(pcie, FIRMWARE_BUS, 0);
	if (device == NULL)
		return pcie;
	mmio_write32(window + FIRMWARE_BAR_OFFSET, device + PCI_BASE_ADDRESS_0);
	mmio_write32(0, device + PCI_BASE_ADDRESS_1);
	mmio_write16(PCI_COMMAND_MEMORY, device + PCI_COMMAND);
	pcie->hb.hb_Flags = PCIHBF_KEEP_SETUP;
	return pcie;
}

/**
 * firmware_map_config() - brcm_pcie_map_config() with the device on another bus.
 * @pcie: the bridge.
 * @bus: the bus number.
 * @devfn: the device and function.
 *
 * Return: the configuration space, or NULL. A link has one device at its end, which may answer to any number.
 */
static APTR firmware_map_config(struct brcm_pcie *pcie, ULONG bus, ULONG devfn)
{
	return bus == FIRMWARE_BUS && (devfn >> 3) != 0 ? NULL : brcm_pcie_map_config(pcie, bus, devfn);
}

/* The library side is the real module's, and calls these two in place of the real ones */
#define brcm_pcie_attach firmware_attach
#define brcm_pcie_map_config firmware_map_config
#include "hostbridge/brcmstb/brcmstb_lib.c"
