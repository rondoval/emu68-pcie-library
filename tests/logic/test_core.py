# SPDX-License-Identifier: GPL-2.0-only
"""pcie.library itself (LogicCore): which bridges it offers to a module, and what a driver learns of the addresses
behind one, from GetBoardAttrsA() and from pci_logic_to_physic_addr()."""
from __future__ import annotations

import pytest

pytestmark = pytest.mark.logic

OUTBOUND = "outbound=0xc0000000,0xfa000000,0x04000000"
IDENTITY = "inbound=0,0,0,0,0x80000000"
LOW, HIGH = (0x01000000, 0x31A00000), (0x40000000, 0x79800000)     # the CM4's Fast RAM


@pytest.fixture
def core(logic_program, blobs):
    """The steps' results."""
    def run(*steps: str) -> list[dict[str, str]]:
        found = logic_program("LogicCore").run(*steps, volumes={"TREES": blobs}).steps()
        assert all(step["balanced"] == "yes" for step in found), "a library, a semaphore or Forbid() is left"
        return found
    return run


def ram(*blocks: tuple[int, int]) -> list[str]:
    """The steps that add blocks of Fast RAM."""
    return [f"ram={start:#x},{end:#x}" for start, end in blocks]


def numbers(step: dict[str, str], *names: str) -> tuple[int, ...]:
    """Facts that are hex numbers."""
    return tuple(int(step[name], 16) for name in names)


@pytest.mark.parametrize("tree, nodes", [
    ("cm4", ["pcie@7d500000"] * 2),
    ("cm4-guest", ["pcie@7d500000"] * 2),
    ("pi5", ["pcie@1000110000", "pcie@1000120000"]),
    ("pi5-guest", ["pcie@1000110000"]),
    ("reserved", []),
])
def test_only_bridges_left_to_drivers_are_offered(core, tree, nodes):
    """Today's Pi 5 tree leaves the RP1's bridge to drivers too; the module declines it. Each name in "compatible"
    has its module, and here every one declines: the CM4's bridge has two."""
    step = core(f"tree=TREES:{tree}.dtb", "attach")[-1]
    assert [value.split()[0] for key, value in sorted(step.items()) if key.startswith("offer.")] == nodes


@pytest.mark.parametrize("inbound, offset", [
    (IDENTITY, 0),
    ("inbound=0,0x01000000,0x01000000,0,0x78800000", 0),
    ("inbound=4,0x01000000,0x01000000,0,0x78800000", 0x4_00000000),
    ("inbound=0,0x41000000,0x01000000,0,0x3f000000", 0x40000000),
    ("inbound=0,0,0x40000000,0,0x40000000", 0xFFFFFFFF_C0000000),
])
def test_the_dma_offset_has_64_bits(core, inbound, offset):
    """It starts at the 68k address, not at the CPU's, which core.c makes another one."""
    tags = core(OUTBOUND, inbound, "build", "tags")[-1]
    assert numbers(tags, "dma") == (offset,)
    assert (tags["count"], tags["intact"]) == ("5", "yes")


@pytest.mark.parametrize("inbound, window", [
    (IDENTITY, (0, 0x80000000)),
    ("inbound=0,0x01000000,0x01000000,0,0x78800000", (0x01000000, 0x79800000)),
    ("inbound=4,0x01000000,0x01000000,0,0x3f000000", (0x01000000, 0x40000000)),
    ("inbound=0,0,0,1,0", (0, 0xFFFFFFFF)),
    ("inbound=0,0,0,0x10,0", (0, 0xFFFFFFFF)),
    ("inbound=0,0x80000000,0x80000000,0,0x80000000", (0x80000000, 0xFFFFFFFF)),
])
def test_a_driver_learns_which_ram_the_device_reaches(core, inbound, window):
    """In 68k addresses, whatever the bus calls them; the end stops at 4 GiB."""
    tags = core(OUTBOUND, inbound, "build", "tags")[-1]
    assert numbers(tags, "start", "end") == window


def test_of_several_windows_the_first_is_reported_with_its_offset(core):
    tags = core(OUTBOUND, "inbound=0,0x41000000,0x01000000,0,0x3f000000", "inbound=0,0x80000000,0x40000000,0,0x40000000",
                "build", "tags")[-1]
    assert numbers(tags, "start", "end", "dma") == (0x01000000, 0x40000000, 0x40000000)


@pytest.mark.parametrize("inbound, left", [
    (IDENTITY, [LOW[0], HIGH[0]]),
    ("inbound=0,0,0,0,0x40000000", [LOW[0]]),
    ("inbound=4,0x40000000,0x40000000,0,0x40000000", [HIGH[0]]),
    ("inbound=0,0,0,0,0x01000000", []),
])
def test_the_library_s_own_dma_memory_lies_in_the_window(core, inbound, left):
    step = core(OUTBOUND, inbound, *ram(LOW, HIGH), "build", "pool")[-1]
    assert [int(step[f"block.{i}"], 16) for i in range(int(step["blocks"]))] == left


def test_the_host_offset_leads_from_a_bar_s_pci_address_to_the_68k_s(core):
    tags = core(OUTBOUND, IDENTITY, "build", "tags")[-1]
    assert numbers(tags, "low", "host") == (0xC0000000, 0xFA000000 - 0xC0000000)


def test_without_a_memory_window_the_host_offset_is_0(core):
    tags = core(IDENTITY, "build", "tags")[-1]
    assert numbers(tags, "low", "host") == (0, 0)


def test_a_library_that_does_not_know_the_tag_leaves_the_driver_s_0(core):
    step = core(OUTBOUND, IDENTITY, "build", "unknown-tag")[-1]
    assert (step["count"], step["zero"]) == ("0", "yes")


def test_a_bridge_without_an_inbound_window_is_refused(core):
    assert core(OUTBOUND, "build")[-1]["built"] == "no"


@pytest.mark.parametrize("inbound, offset", [(IDENTITY, 0), ("inbound=0,0x41000000,0x01000000,0,0x78800000", 1 << 30)])
def test_addresses_in_ram_are_translated_there_and_back(core, inbound, offset):
    build, *found = core(OUTBOUND, inbound, *ram(LOW, HIGH), "build", "translate=0x01000000", "translate=0x797fffff",
                         "translate=0x35000000", "translate=0xfa001000")[-5:]
    assert build["regions"] == "3"
    first, last, hole, bar = found
    assert numbers(first, "bus", "back") == (LOW[0] + offset, LOW[0])
    assert numbers(last, "bus", "back") == (HIGH[1] - 1 + offset, HIGH[1] - 1)
    assert numbers(hole, "bus") == (0,), "no RAM there"
    assert numbers(bar, "bus") == (0,), "a BAR is no RAM"


def test_an_address_above_4_gib_is_never_cut_to_32_bits(core):
    """pci_logic_to_physic_addr() returns a pointer; a driver for such a bridge needs PRM_DMAOffset."""
    build, found = core(OUTBOUND, "inbound=4,0x01000000,0x01000000,0,0x78800000", *ram(LOW), "build",
                        "translate=0x01000000")[-2:]
    assert (build["built"], build["regions"]) == ("yes", "1")
    assert numbers(found, "bus") == (0,)


def test_ram_outside_the_window_has_no_bus_address(core):
    build, found = core(OUTBOUND, "inbound=0,0x41000000,0x01000000,0,0x3f000000", *ram(LOW, HIGH), "build",
                        "translate=0x40000000")[-2:]
    assert build["regions"] == "2", "the PCI window and the low block"
    assert numbers(found, "bus") == (0,)


def test_an_outbound_window_beyond_32_bits_is_left_out(core):
    step = core("outbound=0xfe000000,0xfa000000,0x04000000", IDENTITY, *ram(LOW), "build")[-1]
    assert (step["built"], step["regions"]) == ("yes", "1")
