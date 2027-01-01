# pcie.library test suite

Host tests: the library's and the host-bridge modules' own sources, built as m68k programs and run
under vamos on device trees. They touch no register and need no Amiga. What only hardware shows (the
link, DMA, an interrupt arriving) is not covered here, but for one module to test by hand (below).

```sh
tests/run.sh host                 # everything, a few seconds
tests/run.sh host -k reserved     # pytest options go through
```

The suite builds on the stack's common test harness (emu68-common's `testing/README.md`), which it takes
from the stack's install tree, so build this component first, from the root of the stack:
`scripts/docker-build.sh --target emu68-pcie-library`. It also needs vamos (installed into
`tests/.venv` at the first run) and `dtc`. For a build in other folders set `EMU68_TESTING` to
`<install dir>/share/emu68-testing` and give `--build-dir` and `--install-dir`.

| Part | What it covers |
|---|---|
| `logic/bridge.c`, `test_bridge.py` | `LogicBridge`: the windows the BCM2711 module reads from its node, and the interrupts of both bridges |
| `logic/bridge2712.c`, `test_bridge.py` | `LogicBridge2712`: what the BCM2712 module reads from its node (registers, resets, windows, the interrupt controller that can receive its messages and the window to it, the slot's power switch), on both forms of the tree, and which bridges it refuses: the RP1's above all |
| `logic/describe.c`, `describe.h` | The steps both programs share: what a module describes, as text |
| `logic/lines.c`, `lines.h` | More steps of both: the interrupt lines of a node, and their use with a model of `interrupt.library`, of `gic400.library` alone, and with neither |
| `logic/core.c`, `test_core.py` | `LogicCore`: which nodes are offered to a module, the regions made of a bridge's windows, `PRM_DMAOffset`, `PRM_DMAWindow` and `PRM_PCIToHostOffset`, the RAM the library's own DMA pool keeps, address translation; what is kept of a bus the firmware has set up, and what is written to it; which BAR sizes are taken from the tree; what receives a bridge's messages (the bridge's slots, or the controller the module reports, with a model of `interrupt.library`), each case that falls back to the bridge, and the calls made for a server, a mask and a free |
| `hardware/firmware2712.c` | A module for a Pi 5, see below |
| `trees/` | Trees nobody has: each is emu68-common's `cm4-guest`, `cm4`, `pi5-guest` or `pi5-v26` with one thing changed, as its first comment says; `pc-devices` is a PC with the PCI devices in the tree |
| `gates/` | Kernel-doc and complexity of the two programs; no peripheral address written into the component's source |

**The trees** `cm4` and `pi5` are dumps of real machines, in the form today's Emu68 gives them. `cm4-guest`
and `pi5-guest` are the same boards in the new form, with the `guest-ranges` flag
(`docs/devicetree-contract.md` of emu68-driver-stack). They live in emu68-common.

**The programs include the source under test**, so its static functions are in reach. The header comment
of each lists its steps. The harness's fake Exec lacks some calls the library makes; `core.c` adds them.

**On a Pi 5: `PCIHBF_KEEP_SETUP`.** No Pi has firmware that sets the slot's device up for the OS, so
`hardware/firmware2712.c` is the Pi 5's bridge module with that added: it puts the device on bus 3 and its
first BAR at 0x88040000 for the 68k, which the library never chooses, and sets the flag. It is built with
the library and never installed. Copy
`build/emu68-pcie-library/tests/hardware/bcm2712-pcie-firmware.hostbridge` to
`LIBS:bcm2712-pcie.hostbridge` and reboot. The test passes if `lspci` shows that bus and that address, and
the NVMe drive in the slot works. Then put the real module back. The drive must be one with a BAR of at
most 256 KiB, and not the one the Amiga boots from.
