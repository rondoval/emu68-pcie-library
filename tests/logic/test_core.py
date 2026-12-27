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


# Where the message interrupts come from (pci_msg.c). The Pi 5's slot names MIP1 as its "msi-parent"; the CM4's
# bridge names itself.
CM4_BRIDGE, PI5_BRIDGE = "/scb/pcie@7d500000", "/axi/pcie@1000110000"
MIP1 = "msi-controller@1000131000"
MIP_ADDRESS = (0xFF, 0xFFFFF000)                    # where a device writes MIP1's messages
SLOTS = "slots=32"                                  # the bridge's own, as both Broadcom bridges have them
WINDOW = f"window={MIP_ADDRESS[0]:#x},{MIP_ADDRESS[1]:#x},0x1000"
INTLIB = f"intlib=8,{MIP_ADDRESS[0]:#x},{MIP_ADDRESS[1]:#x}"
BLOCK = ("tree=TREES:pi5-guest.dtb", SLOTS, WINDOW, INTLIB, f"choose={PI5_BRIDGE}")
BRIDGE = ("tree=TREES:cm4-guest.dtb", SLOTS, f"choose={CM4_BRIDGE}")
FIRST_NUMBER, FIRST_VALUE = 1024, 8                 # the fake controller's line 0: its number and its value
SLOT_ADDRESS, SLOT_VALUE = "0x0fffffffc", 0x6540    # the fake bridge's own slots
EDGE, UNCHECKED, MSG_BLOCK = 1, 4, 1
OK = 0


def calls(step: dict[str, str]) -> list[str]:
    """What a step called in the host bridge module and in interrupt.library."""
    return [step[f"call.{index}"] for index in range(int(step["calls"]))]


def messages(step: dict[str, str]) -> list[tuple[int, str, int]]:
    """The messages a step got: token, address, value."""
    found = []
    for index in range(int(step["messages"])):
        token, address, value = step[f"message.{index}"].split()
        found.append((int(token), address, int(value, 16)))
    return found


def from_block(*lines: int, first_token: int = 0) -> list[tuple[int, str, int]]:
    """What the fake controller's lines look like as messages, in the places from first_token on."""
    return [(first_token + index, "0xfffffff000", FIRST_VALUE + line) for index, line in enumerate(lines)]


def test_a_bridge_that_names_itself_takes_its_messages_itself(core):
    """The CM4. Nobody is asked, though interrupt.library and a window are there."""
    step = core("tree=TREES:cm4-guest.dtb", SLOTS, WINDOW, INTLIB, f"choose={CM4_BRIDGE}")[-1]
    assert (step["source"], int(step["room"]), step["asked"], calls(step)) == ("bridge", 32, "nobody", [])
    assert step["taker"] == "test"      # GetBoardAttrsA(PRM_MessageController): the bridge's name


def test_the_block_the_tree_names_takes_the_messages_when_all_is_there(core):
    """The Pi 5's slot. One message is asked for, to learn the address, and given back."""
    step = core(*BLOCK)[-1]
    assert (step["source"], step["asked"], step["taker"]) == ("block", MIP1, MIP1)
    assert calls(step) == ["alloc 1 0", f"free {FIRST_NUMBER} 0"]


@pytest.mark.parametrize("given, asked, called", [
    ((SLOTS, WINDOW), "nobody", []),                                            # no interrupt.library
    ((SLOTS, INTLIB), "nobody", []),                                            # the bridge passes nothing on
    ((SLOTS, WINDOW, "intlib=0,0,0"), MIP1, ["alloc 1 0"]),                     # no module for the block
    ((SLOTS, "window=0xff,0xffffe000,0x1000", INTLIB), MIP1, ["alloc 1 0", f"free {FIRST_NUMBER} 0"]),
], ids=["no interrupt.library", "no window", "no controller", "a window to another address"])
def test_when_something_is_missing_the_bridge_s_own_slots_are_used(core, given, asked, called):
    """An Emu68 without interrupt.library, a device tree without the record for the window, an install without the
    module: the slot's devices get their interrupts as before. Nothing stays open or set aside."""
    step = core("tree=TREES:pi5-guest.dtb", *given, f"choose={PI5_BRIDGE}")[-1]
    assert (step["source"], int(step["room"]), step["asked"], calls(step)) == ("bridge", 32, asked, called)
    assert step["taker"] == "test"


def test_the_block_s_messages_carry_its_address_and_values(core):
    step = core(*BLOCK, "any=3")[-1]
    assert messages(step) == from_block(0, 1, 2)
    assert calls(step) == ["alloc 3 0"]


def test_a_device_gets_as_many_messages_as_the_block_has(core):
    """The block answers all or none, so fewer are asked for until it agrees."""
    step = core(*BLOCK, "any=10")[-1]
    assert messages(step) == from_block(*range(8))
    assert calls(step) == ["alloc 10 0", "alloc 9 0", "alloc 8 0"]


def test_a_block_of_messages_is_asked_for_as_one(core):
    steps = core(*BLOCK, "any=1", "block=4", "block=16")
    assert messages(steps[-2]) == from_block(4, 5, 6, 7, first_token=1)
    assert calls(steps[-2]) == [f"alloc 4 {MSG_BLOCK}"]
    assert messages(steps[-1]) == []


def test_a_server_of_the_block_s_message_goes_to_interrupt_library_unchecked(core):
    """Held back and let through at the interrupt controller; removed and given back there."""
    steps = core(*BLOCK, "any=2", "server=1", "mask=1,1", "mask=1,0", "unserver=1", "give=0,2", "any=1")
    line = FIRST_NUMBER + 1
    assert (int(steps[-6]["result"]), calls(steps[-6])) == (OK, [f"add {line} {EDGE | UNCHECKED}"])
    assert (calls(steps[-5]), calls(steps[-4])) == ([f"disable {line} 0"], [f"enable {line} 0"])
    assert calls(steps[-3]) == [f"rem {line} 0"]
    assert calls(steps[-2]) == [f"free {FIRST_NUMBER} 0", f"free {line} 0"]
    assert messages(steps[-1]) == from_block(0)


def test_the_bridge_s_own_slots_work_as_before(core):
    steps = core(*BRIDGE, "any=2", "server=1", "mask=1,1", "mask=1,0", "unserver=1", "give=0,2", "block=4")
    assert messages(steps[-7]) == [(0, SLOT_ADDRESS, SLOT_VALUE), (1, SLOT_ADDRESS, SLOT_VALUE + 1)]
    assert (int(steps[-6]["result"]), calls(steps[-6])) == (OK, ["bridge-add 1 0"])
    assert (calls(steps[-5]), calls(steps[-4]), calls(steps[-3])) == \
        (["bridge-mask 1 1"], ["bridge-mask 1 0"], ["bridge-rem 1 0"])
    assert calls(steps[-2]) == []
    assert [token for token, _, _ in messages(steps[-1])] == [0, 1, 2, 3]


def test_the_bridge_s_slots_give_out_no_more_than_there_are(core):
    steps = core("tree=TREES:cm4-guest.dtb", "slots=4", f"choose={CM4_BRIDGE}", "any=3", "block=2", "any=4")
    assert len(messages(steps[-3])) == 3 and messages(steps[-2]) == [] and len(messages(steps[-1])) == 1


def test_giving_the_block_up_closes_interrupt_library(core):
    """The fixture's check: after the step nothing is open."""
    core(*BLOCK, "unchoose")
