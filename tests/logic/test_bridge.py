# SPDX-License-Identifier: GPL-2.0-only
"""What the host bridge modules read from the device tree (LogicBridge): the BCM2711's windows on the CM4's tree as
it is today and with "guest-ranges", on trees nobody has, and the interrupts of both chips. The rules are those of the
device tree contract (emu68-driver-stack/docs/devicetree-contract.md, 5.2)."""
from __future__ import annotations

import pytest

pytestmark = pytest.mark.logic

CM4 = "/scb/pcie@7d500000"
PI5 = "/axi/pcie@1000110000"

GIB = 1 << 30
PCI, HOST, SIZE = 0xC0000000, 0x6_00000000, 0x04000000              # the CM4's outbound window
RAM, RAM_SIZE = 0x01000000, 0x77800000                              # the CM4's RAM, as cm4-guest states it


@pytest.fixture
def bridge(logic_program, blobs):
    """What one step finds on a node of a tree."""
    def run(tree: str, step: str) -> dict[str, str]:
        found = logic_program("LogicBridge").run(f"tree=TREES:{tree}.dtb", step, volumes={"TREES": blobs}).steps()
        return found[-1]
    return run


def window(step: dict[str, str], name: str) -> tuple[int, ...]:
    """A window's PCI address, CPU address, 68k address and size."""
    return tuple(int(word, 16) for word in step[name].split())


def pins(step: dict[str, str]) -> list[int]:
    """The GIC-400 interrupts of INTA to INTD."""
    return [int(step[f"pin.{pin}"]) for pin in range(1, 5)]


@pytest.mark.parametrize("tree, registers, memory, inbound", [
    ("cm4", 0xF7500000, 0xFA000000, (0, 0, 0, 2 * GIB)),
    ("cm4-guest", 0xFD500000, 0xF8000000, (RAM, RAM, RAM, RAM_SIZE)),
])
def test_the_cm4_s_bridge_is_set_up_alike_on_both_forms_of_the_tree(bridge, tree, registers, memory, inbound):
    """Only where the registers and the PCI memory are differs, and that the new tree says which part of the window is RAM."""
    step = bridge(tree, f"describe={CM4}")
    assert step["found"] == "yes"
    assert int(step["registers"], 16) == registers
    assert window(step, "outbound.0") == (PCI, HOST, memory, SIZE) and "outbound.1" not in step
    assert window(step, "programmed")[:2] + window(step, "programmed")[3:] == (0, 0, 2 * GIB)
    assert window(step, "inbound.0") == inbound and "inbound.1" not in step
    assert (int(step["msi"]), pins(step)) == (180, [175, 176, 177, 178])


@pytest.mark.parametrize("tree, node, msi, intx", [
    ("cm4", CM4, 180, [175, 176, 177, 178]),
    ("cm4-guest", CM4, 180, [175, 176, 177, 178]),
    ("pi5", PI5, 256, [251, 252, 253, 254]),
    ("pi5-guest", PI5, 256, [251, 252, 253, 254]),
])
def test_both_chips_interrupts_are_found(bridge, tree, node, msi, intx):
    step = bridge(tree, f"interrupts={node}")
    assert (int(step["msi"]), pins(step)) == (msi, intx)


@pytest.mark.parametrize("tree", ["pi5", "pi5-guest"])
def test_the_pi5_s_resets_are_found_on_both_forms_of_the_tree(logic_program, blobs, tree):
    """The calibration block and the reset controller are on /soc. The bridge's line is 43, bit 11 of the second bank."""
    step = logic_program("LogicBridge2712").run(f"tree=TREES:{tree}.dtb", f"resets={PI5}",
                                                volumes={"TREES": blobs}).steps()[-1]
    assert [int(step[name], 16) for name in ("rescal", "bank", "bit")] == [0xF6119500, 0xF7504318 + 0x18, 1 << 11]


def test_without_the_flag_the_window_stops_at_2_gib(bridge):
    """The firmware's window is as large as the board's RAM; the 68k has none beyond 2 GiB, and the outbound window
    and the address of the MSI messages lie above."""
    step = bridge("large-window", f"describe={CM4}")
    assert step["found"] == "yes"
    assert window(step, "programmed") == window(step, "inbound.0") == (0, 0, 0, 2 * GIB)


def test_a_window_above_4_gib_is_programmed_as_the_tree_says(bridge):
    step = bridge("above-4-gib", f"describe={CM4}")
    assert step["found"] == "yes"
    assert window(step, "programmed")[:2] + window(step, "programmed")[3:] == (0x4_00000000, 0, 2 * GIB)
    assert window(step, "inbound.0") == (0x4_00000000 + RAM, RAM, RAM, RAM_SIZE)


def test_ram_at_another_host_address_keeps_its_68k_address_and_ends_with_the_window(bridge):
    step = bridge("ram-moved", f"describe={CM4}")
    assert step["found"] == "yes"
    assert window(step, "inbound.0") == (RAM + GIB, RAM + GIB, RAM, 2 * GIB - (RAM + GIB))


def test_the_range_that_has_the_ram_inside_the_window_counts(bridge):
    """The two before it are not the RAM, and the RAM out of the window's reach."""
    step = bridge("ram-third", f"describe={CM4}")
    assert step["found"] == "yes"
    assert window(step, "inbound.0") == (RAM, RAM, RAM, RAM_SIZE)


@pytest.mark.parametrize("tree", ["window-size", "window-empty", "window-misaligned", "window-host-address",
                                  "window-over-msi", "ram-outside", "no-outbound"])
def test_a_tree_the_bridge_cannot_follow_is_refused(bridge, tree):
    assert bridge(tree, f"describe={CM4}")["found"] == "no"
