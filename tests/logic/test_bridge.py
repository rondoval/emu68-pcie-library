# SPDX-License-Identifier: GPL-2.0-only
"""What the host bridge modules read from the device tree. LogicBridge: the BCM2711's windows on the CM4's tree as
it is today and with "guest-ranges", on trees nobody has, and the interrupts of both chips. LogicBridge2712: the
Pi 5's port, on the tree with "guest-ranges" and on that of Emu68 26.0, which has none. The rules are those of the
device tree contract (emu68-driver-stack/docs/devicetree-contract.md, 5.2)."""
from __future__ import annotations

import pytest

pytestmark = pytest.mark.logic

CM4 = "/scb/pcie@7d500000"
PI5 = "/axi/pcie@1000110000"
PI5_RP1 = "/axi/pcie@1000120000"                                     # the RP1's bridge: the PiStorm's bus depends on it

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
    """The interrupt lines of INTA to INTD."""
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


@pytest.mark.parametrize("tree, node, msi, intx", [
    ("cm4", CM4, 180, [175, 176, 177, 178]),
    ("cm4-guest", CM4, 180, [175, 176, 177, 178]),
    ("pi5", PI5, 256, [251, 252, 253, 254]),
    ("pi5-v26", PI5, 256, [251, 252, 253, 254]),
    ("pi5-guest", PI5, 256, [251, 252, 253, 254]),
])
def test_both_chips_interrupts_are_found(logic_program, blobs, tree, node, msi, intx):
    """With gic400.library, whose numbers are the GIC's own."""
    step = logic_program("LogicBridge").run(f"tree=TREES:{tree}.dtb", "libraries=gic400", f"interrupts={node}",
                                            volumes={"TREES": blobs}).steps()[-1]
    assert (int(step["msi"]), pins(step)) == (msi, intx)


# The slot's power: GPIO 28 of the RP1, pin 0 of its second bank, as the Pi's bootloader leaves it.
CTRL, DRIVES, HIGH = 0xF30D4004, 0xF30E4004, 0xF30E4000     # its function, "output enable", its level
SLOT_ON = {CTRL: 5, DRIVES: 1, HIGH: 1}


@pytest.fixture
def bridge2712(logic_program, blobs):
    """What the BCM2712's module finds on a node of a tree: describe, and its own details."""
    def run(tree: str, registers: dict[int, int] | None = None, version: int = 2, node: str = PI5) -> tuple[dict[str, str], dict[str, str]]:
        made = [f"register={address:#x},{value:#x}" for address, value in (registers or {}).items()]
        *_, found, details = logic_program("LogicBridge2712").run(
            f"version={version}", f"tree=TREES:{tree}.dtb", *made, f"describe={node}", "details",
            volumes={"TREES": blobs}).steps()
        return found, details
    return run


def test_the_pi5_s_port_is_described_from_the_tree(bridge2712):
    """The calibration block and the reset controller are on /soc; the bridge's line is 43, bit 11 of the second bank."""
    step, details = bridge2712("pi5-guest", SLOT_ON)
    assert step["found"] == "yes"
    assert int(step["registers"], 16) == 0xF6110000
    assert window(step, "outbound.0") == (0xC0000000, 0x1B_00000000, 0x80000000, 0x30000000) and "outbound.1" not in step
    assert window(step, "programmed")[:2] + window(step, "programmed")[3:] == (0, 0, 2 * GIB)
    assert window(step, "inbound.0") == (RAM, RAM, RAM, 0x77000000) and "inbound.1" not in step
    assert [int(details[name]) for name in ("rescal", "bank", "bit")] == [0xF6119500, 0xF7504318 + 0x18, 1 << 11]
    assert [int(details[name]) for name in ("slot_power", "lanes", "generation")] == [0xF30E4000, 1, 2]


@pytest.mark.parametrize("version", [1, 2])
def test_the_pi5_s_port_is_found_on_emu68_26_0_too(bridge2712, version):
    """Without "guest-ranges" the outbound window is the one Emu68 states for the port, and the inbound window is the
    first 2 GiB at their own addresses, where the firmware has the RAM at 0x10_00000000."""
    step, details = bridge2712("pi5-v26", SLOT_ON, version)
    assert step["found"] == "yes"
    assert int(step["registers"], 16) == 0xF6110000
    assert window(step, "outbound.0") == (0xC0000000, 0x1B_00000000, 0x80000000, 0x30000000) and "outbound.1" not in step
    assert window(step, "programmed") == window(step, "inbound.0") == (0, 0, 0, 2 * GIB) and "inbound.1" not in step
    assert [int(details[name]) for name in ("rescal", "bank", "bit")] == [0xF6119500, 0xF7504318 + 0x18, 1 << 11]
    assert [int(details[name]) for name in ("slot_power", "lanes", "generation")] == [0xF30E4000, 1, 2]


@pytest.mark.parametrize("tree, node", [
    ("pi5-v26", PI5_RP1),               # free by its status, and it has registers and windows
    ("pi5", PI5_RP1),                   # the same on a beta
    ("pi5-v26-no-port", PI5_RP1), ("pi5-v26-no-port", PI5),         # nothing says which one is for drivers
    ("pi5-v26-port-incomplete", PI5),
])
def test_without_the_flag_only_the_port_that_emu68_names_is_taken(bridge2712, tree, node):
    """Taking the RP1's bridge would stop the PiStorm's bus."""
    assert bridge2712(tree, SLOT_ON, 1, node)[0]["found"] == "no"


def test_the_cm5_s_slot_power_is_found_too(bridge2712):
    step, details = bridge2712("cm5", SLOT_ON)
    assert (step["found"], int(details["slot_power"])) == ("yes", 0xF30E4000)


@pytest.mark.parametrize("tree, registers", [
    ("pi5-guest", SLOT_ON | {CTRL: 1}),         # not a plain GPIO
    ("pi5-guest", SLOT_ON | {DRIVES: 0}),       # an input
    ("pi5-guest", SLOT_ON | {HIGH: 0}),         # the supply is off
    ("cm5", SLOT_ON | {DRIVES: 0}),             # a carrier board that uses the pin for something else
    ("pi5-pin-taken", SLOT_ON),
    ("pi5-other-board", SLOT_ON),
    ("pi5-no-gpio", SLOT_ON),
])
def test_the_slot_s_power_is_left_alone(bridge2712, tree, registers):
    step, details = bridge2712(tree, registers)
    assert (step["found"], int(details["slot_power"])) == ("yes", 0)


MIP1_PCI, MIP1_REGISTERS, MIP_BYTES = 0xFF_FFFFF000, 0x10_00131000, 0x1000


def test_the_record_for_the_block_that_takes_the_slot_s_messages_becomes_a_window(bridge2712):
    """The module reports MIP1, the block "msi-parent" names, and the window to its registers. The window for the RAM
    is as without the record."""
    step, _ = bridge2712("pi5-message-window", SLOT_ON)
    assert step["found"] == "yes"
    assert window(step, "message") == (MIP1_PCI, MIP1_REGISTERS, 0, MIP_BYTES)
    assert step["receiver"] == "msi-controller@1000131000"
    assert window(step, "inbound.0") == (RAM, RAM, RAM, 0x77000000) and "inbound.1" not in step
    assert window(step, "programmed")[:2] + window(step, "programmed")[3:] == (0, 0, 2 * GIB)


@pytest.mark.parametrize("tree", [
    "pi5-no-message-window",            # an Emu68 that drops the record
    "pi5-message-window-elsewhere",     # a record that leads to another block than "msi-parent" names
])
def test_without_a_record_for_that_block_no_other_receiver_is_reported(bridge2712, tree):
    step, _ = bridge2712(tree, SLOT_ON)
    assert step["found"] == "yes" and "message" not in step and "receiver" not in step


def test_the_cm4_s_bridge_takes_its_messages_itself_and_has_no_such_window(bridge):
    step = bridge("cm4-guest", f"describe={CM4}")
    assert "message" not in step and "receiver" not in step


def test_the_pi5_s_window_with_the_ram_elsewhere_on_the_bus(bridge2712):
    step, _ = bridge2712("pi5-ram-moved")
    assert step["found"] == "yes"
    assert window(step, "inbound.0") == (RAM + GIB, RAM + GIB, RAM, 2 * GIB - (RAM + GIB))


@pytest.mark.parametrize("tree", ["pi5-no-outbound", "pi5-window-host-address", "pi5-no-dma"])
def test_a_tree_the_pi5_s_bridge_cannot_use_is_refused(bridge2712, tree):
    assert bridge2712(tree)[0]["found"] == "no"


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


# What HBAddIntServer() answers: pcihostbridge.h
OK, BUSY, NO_INTERRUPT = 0, -1, -2
SHIFT = 1000                # what the model of interrupt.library adds to a number of the GIC


@pytest.fixture
def lines(logic_program, blobs):
    """A bridge's interrupt lines, taken as its module takes them on an Emu68 with the given interrupt library."""
    def run(program: str, tree: str, node: str, libraries: str) -> dict[str, str]:
        return logic_program(program).run(
            f"tree=TREES:{tree}.dtb", f"libraries={libraries}", f"lines={node}", volumes={"TREES": blobs}).steps()[-1]
    return run


BRIDGES = [("LogicBridge", "cm4-guest", CM4, 180, 175), ("LogicBridge2712", "pi5-guest", PI5, 256, 251),
           ("LogicBridge2712", "pi5-v26", PI5, 256, 251)]


@pytest.mark.parametrize("program, tree, node, msi, inta", BRIDGES)
def test_with_interrupt_library_the_lines_are_its_own_and_a_pin_is_shared(lines, program, tree, node, msi, inta):
    """The numbers are the library's, not the GIC's, and two devices on one pin both get a server."""
    step = lines(program, tree, node, "interrupt")
    assert (step["library"], int(step["slots"]), step["receiving"]) == ("interrupt", 32, "yes")
    assert (int(step["msi"]), step["level"]) == (SHIFT + msi, "yes")
    assert (int(step["first"]), int(step["second"])) == (OK, OK)
    assert (int(step["pin"]), int(step["shared"])) == (SHIFT + inta, 2)
    assert (int(step["left"]), int(step["open"])) == (0, 0)


@pytest.mark.parametrize("program, tree, node, msi, inta", BRIDGES)
def test_with_gic400_library_alone_a_pin_has_one_server(lines, program, tree, node, msi, inta):
    """An Emu68 without interrupt.library: the GIC's numbers, and the second device on a pin is refused."""
    step = lines(program, tree, node, "gic400")
    assert (step["library"], int(step["slots"]), step["receiving"]) == ("gic400", 32, "yes")
    assert (int(step["msi"]), step["level"]) == (msi, "yes")
    assert (int(step["first"]), int(step["second"])) == (OK, BUSY)
    assert (int(step["pin"]), int(step["shared"])) == (inta, 1)
    assert (int(step["left"]), int(step["open"])) == (0, 0)


@pytest.mark.parametrize("program, tree, node, msi, inta", BRIDGES)
def test_with_no_interrupt_library_the_bridge_has_no_interrupt(lines, program, tree, node, msi, inta):
    """It offers no message slot, leaves the bridge's message reception off and refuses every server."""
    step = lines(program, tree, node, "none")
    assert (step["library"], int(step["slots"]), step["receiving"]) == ("none", 0, "no")
    assert (int(step["msi"]), int(step["pin"])) == (-1, -1)
    assert (int(step["first"]), int(step["second"])) == (NO_INTERRUPT, NO_INTERRUPT)
    assert (int(step["left"]), int(step["open"])) == (0, 0)
