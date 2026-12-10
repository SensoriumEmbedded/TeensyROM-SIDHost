# TeensyROM SIDHost

A SID player for the TeensyROM+, built as an *extension host*: a third firmware
image that lives in its own flash slot and is installed and removed without
reflashing the board. It plays a `.sid` by emulating the tune on the Teensy
(MOS 6502 and 6526 cores from floooh's chips, zlib) and replaying each SID write
to the real chip by DMA, on the bus cycle the emulated machine made it. The real
C64 runs only a small cartridge stub, with interrupts off; the host scans its
keyboard and draws its screen while the C64 is held for the SID writes.

Status: Phases 0-2 are done (emulation checked against siddump over the HVSC
collection, cycle-scheduled playback, subsong and pause keys, bus capture
comparison against a real 6510), and so are Phase 3's visualizations: F1 shows
the SID's registers as the tune writes them, F3 a piano roll, F5 an oscilloscope
per voice, F7 a spectrum analyzer, and F8 (Shift+F7) the player's own counters.
Keys follow the menu's SID player: +/- change song, P, F4 or Space pause, CRSR
left/right and up/down change the speed by 0.25 % and 2 %, repeating while held
(L switches linear and log, D goes back to normal), and 1-3 mute a voice of the
first SID on the chip: its note fades out, and unmuted it comes back with a
fresh attack. The views keep showing what the tune plays, with the muted voice
drawn in grey and an x for its digit on the help row. At launch the host tests
the machine's SID, 6581 or 8580, as tunes do, and its model answers combined
waveforms as that chip does (an 8580's as the AND of their parts, an
approximation); the spectrum's filter is an approximation too. An RSID runs on
the machine's own KERNAL and BASIC, read once a launch (a KERNAL the check does
not recognize leaves it on a small stand-in, with a line on the screen). BASIC
tunes are open.

## Layout

| Path | What |
|---|---|
| `host/` | The host sketch: `SIDHost.ino`, the emulated machine (`SidMachine`), the bus player (`SidBus.h`) and the vendored chip cores. Flat, because the core's `--host-sketch` overlay does not descend into directories. |
| `stub/` | The C64 half: an 8 KB cartridge (ACME). Its header, `host/SIDHostStub.bin.h`, is committed. |
| `tests/` | The native harness and its tests. Plain C++17, no Arduino. |
| `tools/` | `build-host.mjs`, `build-stub.mjs`, the HVSC corpus checker and its README. |

## Depends on the TeensyROM core

The host is overlaid onto the core's minimal sketch and includes its `Common/`
headers (`ISRs.c`, `DMAControl.c`, `VMRegistry.h` and others), so a build needs a
core checkout. `CORE_PIN` names the core commit this was last verified against.
Launching a tune from the menu (Shift+S on a `.sid`) needs a core firmware with
that key, which the core's `main` has had since PR #123; Return still plays it
in the menu's own player.

```
set TR_CORE=C:\path\to\TeensyROM
npm run build:host -- --out C:/tr-build/sidhost-fw     # writes the .TRH
npm run build:stub                                      # only after changing stub/
npm test                                                # native harness tests
```

Needs Node 24 and a `c++` on PATH for the tests. The `.TRH` installs like any
extension host; see the core's `docs/Architecture/Extension-Hosts.md`.

## License

MIT, see `LICENSE.md`. The vendored `m6502.h` and `m6526.h` are zlib-licensed
and carry their own notices.
