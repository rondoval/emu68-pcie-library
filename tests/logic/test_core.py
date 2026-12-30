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
    assert (build["built"], build["regions"]) == ("yes", "2")
    assert numbers(found, "bus") == (0,)


def test_ram_outside_the_window_has_no_bus_address(core):
    build, found = core(OUTBOUND, "inbound=0,0x41000000,0x01000000,0,0x3f000000", *ram(LOW, HIGH), "build",
                        "translate=0x40000000")[-2:]
    assert build["regions"] == "2", "the PCI window and the low block"
    assert numbers(found, "bus") == (0,)


# A window above 4 GiB on the bus, and a device's registers in it: a PC's firmware put an xHCI controller there.
ABOVE = ("outbound=0x12000000,0xfa000000,0x02000000", "outbound-high=2")
KEPT_ABOVE = "kept=0,2,0x12000000,0x4000"


def test_a_bar_above_4_gib_has_a_68k_address_but_no_32_bit_pci_address(core):
    """pci_logic_to_physic_addr() must not return 0x12000000, which is somewhere else."""
    kept, first, last = core(*ABOVE, IDENTITY, *ram(LOW), "build", KEPT_ABOVE, "translate=0xfa000000",
                             "translate=0xfa003fff")[-3:]
    assert numbers(kept, "virtual") == (0xFA000000,)
    assert numbers(first, "bus") == numbers(last, "bus") == (0,)


@pytest.mark.parametrize("window", [ABOVE, ("outbound=0xfe000000,0xfa000000,0x04000000",)], ids=["above", "across"])
def test_no_bar_is_placed_in_a_window_above_4_gib(core, window):
    """Such a window is there for addresses that somebody else assigned. The tags have 32 bits, so they speak of none."""
    build, tags, _, step = core(*window, IDENTITY, "build", "tags", REGISTERS, "configure")[-4:]
    assert build["regions"] == "1"
    assert numbers(tags, "low", "host") == (0, 0)
    assert assigned(step) == {}
    assert numbers(step, "command") == (MASTER,)


# A module and the library need not be of the same age (libraries/pcihostbridge.h).
FIRST_SIZE, TODAY_SIZE = 40, 44                     # struct PCIHostBridge without hb_Flags, and with it
KEEP_SETUP = 1                                      # PCIHBF_KEEP_SETUP


def attached(core, size: int, flags: int) -> dict[str, str]:
    """What became of the one bridge of the CM4's tree, whose module returned such a structure."""
    return core("tree=TREES:cm4-guest.dtb", f"module={size},{flags:#x}", "attach")[-1]


@pytest.mark.parametrize("size", [FIRST_SIZE, TODAY_SIZE, TODAY_SIZE + 20], ids=["the first", "today's", "a newer one"])
def test_a_module_of_any_age_is_taken(core, size):
    """A field the module does not have reads 0, whatever is in memory behind its structure."""
    step = attached(core, size, 0)
    assert (step["attached"], step["own"]) == ("1", "yes")
    assert numbers(step, "flags") == (0,)


@pytest.mark.parametrize("size, flags", [
    (FIRST_SIZE - 2, 0),
    (TODAY_SIZE, 1 << 31),
    (TODAY_SIZE + 20, 1 << 31),
    (TODAY_SIZE, KEEP_SETUP),
], ids=["too old", "unknown flag", "unknown flag of a newer one", "keep the setup, which the library cannot do yet"])
def test_a_bridge_the_library_cannot_drive_is_detached(core, size, flags):
    step = attached(core, size, flags)
    assert step["attached"] == "0"
    assert "flags" not in step


def test_an_outbound_window_of_an_unknown_kind_is_left_out(core):
    step = core(OUTBOUND, "outbound-flags=4", IDENTITY, *ram(LOW), "build")[-1]
    assert (step["built"], step["regions"]) == ("yes", "1")


@pytest.mark.parametrize("buses, scanning, scanned, mapped", [
    ("0,0,255", "0 1 255", "0 1 1", "0"),
    ("3,0,255", "0 1 255", "0 1 1", "0"),
    ("3,128,191", "128 129 191", "128 129 129", "128"),
], ids=["the only bridge", "a second one", "one whose root bus is 128"])
def test_registers_hold_the_bridge_s_own_bus_numbers(core, buses, scanning, scanned, mapped):
    """The library's numbers run on from one host bridge to the next; the hardware has its own."""
    step = core(OUTBOUND, IDENTITY, "build", f"buses={buses}", "bridge")[-1]
    assert (step["scanning"], step["scanned"], step["mapped"]) == (scanning, scanned, mapped)


# What a device behind the 64 MiB window of OUTBOUND gets (pci_auto.c). A register reads its size as the bits that
# stay 0 after all ones were written, with its type in the low four.
MEMORY, MASTER = 2, 4                               # the command register's bits
REGISTERS = "bar=0,0xffffc004,0xffffffff"           # 64-bit, 16 KiB: fits
REGISTERS_AT_2 = "bar=2,0xffffc000,0"               # 32-bit, 16 KiB: fits
TOO_LARGE = "bar=0,0xf0000004,0xffffffff"           # 64-bit, 256 MiB
HUGE = "bar=0,0x00000004,0xfffffffc"                # 64-bit, 16 GiB: its upper half reads like a 64-bit BAR's lower one
PORTS = "bar=4,0xffffff01,0"                        # 256 bytes of I/O space, for which there is no window
ROM = "bar=6,0xfffe0000,0"                          # 128 KiB
WINDOW_START = 0xFA000000


def configured(core, *bars: str) -> dict[str, str]:
    """What the device with these base address registers has after its configuration."""
    step = core(OUTBOUND, IDENTITY, "build", *bars, "configure")[-1]
    assert step["configured"] == "yes"
    return step


def assigned(step: dict[str, str]) -> dict[int, int]:
    """The 68k address of each BAR that got one."""
    return {int(key[len("bar."):]): int(value, 16) for key, value in step.items() if key.startswith("bar.")}


def test_bars_that_fit_get_an_address_and_are_decoded(core):
    step = configured(core, REGISTERS, REGISTERS_AT_2)
    assert assigned(step) == {0: WINDOW_START, 2: WINDOW_START + 0x4000}
    assert numbers(step, "register.0", "register.1", "register.2") == (0xC0000004, 0, 0xC0004000)
    assert numbers(step, "command") == (MEMORY | MASTER,)


def test_an_address_in_a_bar_is_translated_there_and_back(core):
    first, last, behind = core(OUTBOUND, IDENTITY, "build", REGISTERS, "configure", "translate=0xfa000000",
                               "translate=0xfa003fff", "translate=0xfa004000")[-3:]
    assert numbers(first, "bus", "back") == (0xC0000000, 0xFA000000)
    assert numbers(last, "bus", "back") == (0xC0003FFF, 0xFA003FFF)
    assert numbers(behind, "bus") == (0,)


@pytest.mark.parametrize("bars", [(TOO_LARGE,), (HUGE,), (TOO_LARGE, ROM)], ids=["256 MiB", "16 GiB", "with a ROM"])
def test_memory_is_not_decoded_when_no_memory_bar_has_an_address(core, bars):
    """Such a BAR still holds the ones it was sized with, which is an address like any other. The ROM has an enable
    bit of its own, which stays off."""
    step = configured(core, *bars)
    assert assigned(step) == {}
    assert numbers(step, "command") == (MASTER,)


@pytest.mark.parametrize("first", [TOO_LARGE, HUGE], ids=["256 MiB", "16 GiB"])
def test_a_bar_without_an_address_does_not_disturb_the_next(core, first):
    """The upper half of the 64-bit BAR is no BAR of its own."""
    step = configured(core, first, REGISTERS_AT_2)
    assert assigned(step) == {2: WINDOW_START}
    assert numbers(step, "register.2", "command") == (0xC0000000, MEMORY | MASTER)


def test_io_space_is_not_decoded_without_a_window_for_it(core):
    step = configured(core, REGISTERS, PORTS)
    assert assigned(step) == {0: WINDOW_START}
    assert numbers(step, "command") == (MEMORY | MASTER,)


# What receives the message interrupts (pci_msg.c). The module of the Pi 5's connector reports MIP1 when the bridge
# has a window to it; that of the CM4 reports nothing. How it finds MIP1 is test_bridge.py's.
MIP1 = "msi-controller@1000131000"
RECEIVER = f"receiver=/axi/{MIP1}"
MIP_ADDRESS = (0xFF, 0xFFFFF000)                    # where a device writes MIP1's messages
SLOTS = "slots=32"                                  # the bridge's own, as both Broadcom bridges have them
WINDOW = f"window={MIP_ADDRESS[0]:#x},{MIP_ADDRESS[1]:#x},0x1000"
INTLIB = f"intlib=8,{MIP_ADDRESS[0]:#x},{MIP_ADDRESS[1]:#x}"
PI5 = ("tree=TREES:pi5-guest.dtb", SLOTS, RECEIVER)
BLOCK = (*PI5, WINDOW, INTLIB, "choose")
BRIDGE = ("tree=TREES:cm4-guest.dtb", SLOTS, "choose")
FIRST_NUMBER, FIRST_VALUE = 1024, 8                 # the fake controller's line 0: its number and its value
SLOT_ADDRESS, SLOT_VALUE = "0x0fffffffc", 0x6540    # the fake bridge's own slots
EDGE, UNCHECKED, MSG_BLOCK = 1, 4, 1
OK = 0


def calls(step: dict[str, str]) -> list[str]:
    """What a step called in the host bridge module and in interrupt.library."""
    return [step[f"call.{index}"] for index in range(int(step["calls"]))]


def messages(step: dict[str, str]) -> list[tuple[int, str, int]]:
    """The messages a step got: number, address, value."""
    found = []
    for index in range(int(step["messages"])):
        number, address, value = step[f"message.{index}"].split()
        found.append((int(number), address, int(value, 16)))
    return found


def from_block(*lines: int) -> list[tuple[int, str, int]]:
    """What the fake controller's lines look like as messages."""
    return [(FIRST_NUMBER + line, "0xfffffff000", FIRST_VALUE + line) for line in lines]


def test_without_a_reported_receiver_the_bridge_receives_the_messages(core):
    """The CM4. Nobody is asked, though interrupt.library is there."""
    step = core("tree=TREES:cm4-guest.dtb", SLOTS, INTLIB, "choose")[-1]
    assert (step["source"], int(step["slots"]), step["asked"], calls(step)) == ("bridge", 32, "nobody", [])
    assert step["receiver"] == "test"      # GetBoardAttrsA(PRM_MessageController): the bridge's name


def test_the_reported_receiver_is_used_when_all_is_there(core):
    """The Pi 5's slot. One message is asked for, to learn the address, and given back."""
    step = core(*BLOCK)[-1]
    assert (step["source"], step["asked"], step["receiver"]) == ("block", MIP1, MIP1)
    assert calls(step) == ["alloc 1 0", f"free {FIRST_NUMBER} 0"]


@pytest.mark.parametrize("given, asked, called", [
    ((WINDOW,), "nobody", []),
    ((WINDOW, "intlib=0,0,0"), MIP1, ["alloc 1 0"]),
    (("window=0xff,0xffffe000,0x1000", INTLIB), MIP1, ["alloc 1 0", f"free {FIRST_NUMBER} 0"]),
    (("window=0xff,0xfffff001,0x1000", INTLIB), MIP1, ["alloc 1 0", f"free {FIRST_NUMBER} 0"]),
], ids=["no interrupt.library", "no controller", "a window below the address", "one above it"])
def test_when_something_is_missing_the_bridge_s_own_slots_are_used(core, given, asked, called):
    """An Emu68 without interrupt.library, an install without the controller's module: the devices still get their
    interrupts. Nothing stays open or allocated."""
    step = core(*PI5, *given, "choose")[-1]
    assert (step["source"], int(step["slots"]), step["asked"], calls(step)) == ("bridge", 32, asked, called)
    assert step["receiver"] == "test"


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
    assert messages(steps[-2]) == from_block(4, 5, 6, 7)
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
    assert [number for number, _, _ in messages(steps[-1])] == [0, 1, 2, 3]


def test_the_bridge_s_slots_give_out_no_more_than_there_are(core):
    steps = core("tree=TREES:cm4-guest.dtb", "slots=4", "choose", "any=3", "block=2", "any=4")
    assert len(messages(steps[-3])) == 3 and messages(steps[-2]) == [] and len(messages(steps[-1])) == 1


def test_giving_the_block_up_closes_interrupt_library(core):
    """The fixture's check: after the step nothing is open."""
    core(*BLOCK, "unchoose")
