# TeensyROM SIDHost

A SID player for the TeensyROM+ that runs as a
[Host Extension](https://github.com/SensoriumEmbedded/TeensyROM/blob/main/docs/TR_Host_Extensions.md).
It plays any `.sid` from the HVSC collection on your C64's own SID chip, and turns the
whole C64 screen over to the music: the SID's registers as the tune writes them, a piano
roll, an oscilloscope for each voice and a spectrum analyzer.

The tune runs on the TeensyROM, not on the C64. The TeensyROM emulates the C64 the tune
was written for, and writes each SID register to the real chip on the bus cycle the
tune wrote it. The C64 itself only shows the screen, so a tune can use all of memory and
still have visuals beside it.

<p>
  <img src="media/sidhost-scope.png" alt="SIDHost's oscilloscope view playing Cybernoid, one trace per voice" width="49%">
  <img src="media/sidhost-spectrum.png" alt="SIDHost's spectrum analyzer view playing Commando" width="49%">
</p>

## Current state: alpha

SIDHost 0.2.0 is an alpha. It plays most of HVSC, but parts of the C64 it emulates are
still being built, and some tunes play wrong or not at all. Check the lists below and
[Known limits](#known-limits) before you report a problem.

### What works now

* PSID tunes, 94 % of HVSC. The emulator is checked against siddump across the whole
  collection, and against bus captures from a real C64.
* RSID tunes, on your machine's own KERNAL and BASIC.
* C64 BASIC tunes, run by your machine's own BASIC. Most of them play at about half
  speed for now: see the first item below.
* Five views, the built-in player's keys, voice muting and speed control.
* Tested so far on a C64 Ultimate, a C64 with a Kawari (NTSC and PAL) and an NTSC C128.

### Not yet, and planned

Roughly in the order they will come:

* **BASIC tunes at full speed.** Most of the 579 HVSC tunes written in BASIC play their
  notes from BASIC itself, which keeps the C64's processor busy every cycle. That is more
  than the TeensyROM emulates in real time today, so they play at about half speed. Tunes
  whose BASIC only starts a machine-code player already play at full speed.
* **Badline timing.** Today some RSID tunes timed to the raster drift a little from a
  real C64's timing. With badlines in the emulator they play as on a C64.
* **The silent tunes.** Today about 185 RSID tunes play nothing. They will be fixed cause
  by cause.
* **Sample tunes.** Today the busiest, such as sample players that play through the C64's
  NMI, are more than the TeensyROM can emulate in real time: they stutter, and a short
  key tap can be missed (hold the key a moment longer). Planned: more of them in real
  time, and a key that blanks the screen so no badline delays their writes.
* **Song lengths, playlists and browsing** inside SIDHost, from HVSC's own song length
  and STIL files, with composer pictures and facts. Today a tune plays until you change
  the song or leave.
* **Two and three SIDs** in the views and muting. Today such a tune writes every chip, at
  the addresses its file gives, so they play where your machine has a chip there, but
  muting and the views follow the first one.
* **Launching from a USB drive** and the menu's built-in files. Today Shift+S works only
  on a `.sid` on the SD card.
* **Your own visuals.** A published block of what the SID is doing each frame, so a C64
  program can draw its own effects while SIDHost plays, with an example program that
  uses raster effects to start from.

## What you need

* A **TeensyROM+** (PCB v0.4). Host Extensions use the TR+'s DMA hardware.
* TeensyROM firmware **0.9.1** or later.
* A C64, PAL or NTSC, or a C128, which runs it in C64 mode.
* `.sid` files on the **SD card**, such as the
  [High Voltage SID Collection](https://www.hvsc.c64.org/).
* On a C64 Ultimate or Ultimate64, the same settings as the TR+'s other DMA features:
  see [Installing an extension](https://github.com/SensoriumEmbedded/TeensyROM/blob/main/docs/TR_Host_Extensions.md#installing-an-extension).

## Installing

1. Download the `.TRH` file from this repository's
   [releases page](https://github.com/SensoriumEmbedded/TeensyROM-SIDHost/releases).
2. Copy it to your SD card or USB drive.
3. In the TeensyROM menu, select the `.TRH` file in the file browser. TeensyROM shows
   the extension's name and installs it. The screen goes blank for up to 45 seconds
   while it writes: **do not power off during this time.** TeensyROM restarts when
   it's done.

Only one extension can be installed at a time, so installing SIDHost replaces the one
already installed, MPE for example. Install that one's `.TRH` again to switch back.
To check or remove the installed extension, see
[Checking or removing the installed extension](https://github.com/SensoriumEmbedded/TeensyROM/blob/main/docs/TR_Host_Extensions.md#checking-or-removing-the-installed-extension).

## Playing a tune

* In the TeensyROM menu, open the SD card, highlight a `.sid` and press **Shift+S**.
  The C64 restarts into SIDHost and the tune plays its start song.
* `Return` still plays the tune in TeensyROM's built-in SID player.
* If SIDHost isn't the installed extension, the menu says which one is, and nothing
  restarts.
* To get back to the TeensyROM menu, press `X` or the TeensyROM menu button.

At launch SIDHost tests your SID, 6581 or 8580, the way tunes do, and answers a tune
that reads the chip back as that model would. An RSID tune runs on your machine's own
KERNAL and BASIC (JiffyDOS too), read at launch. A KERNAL SIDHost doesn't recognize
leaves the tune on a small stand-in, with a line on the screen. A BASIC tune can't run
there and stays silent.

## Keys

The keys follow TeensyROM's built-in SID player.

| Key | What it does |
|---|---|
| `+` / `-` | Next or previous song |
| `Space`, `P` or `F4` | Pause and resume |
| CRSR right / left | Speed up or down by a small step (0.25 %), repeating while held |
| CRSR up / down | Speed up or down by a big step (2 %), repeating while held |
| `L` | Switch the speed steps between linear and log |
| `D` | Back to normal speed |
| `1`, `2`, `3` | Mute or unmute a voice. Its note fades out, and unmuted it comes back at once with a fresh attack. The views keep showing what the tune plays, with the muted voice in grey |
| `F1` | Lights: each SID register as the tune writes it, and a bar per voice |
| `F3` | Piano roll: the notes of each voice, scrolling |
| `F5` | Oscilloscope: each voice's waveform, through the filter when the tune routes it there |
| `F7` | Spectrum analyzer |
| `F8` (Shift+F7) | Stats: the player's own counters, for reports |
| `X` | Back to the TeensyROM menu |

## Known limits

Besides what [isn't built yet](#not-yet-and-planned):

* **USB is off** while SIDHost runs, so the TeensyROM can't be controlled remotely until
  you're back in the menu.

## Reporting problems

Open an issue on this repository's
[issues page](https://github.com/SensoriumEmbedded/TeensyROM-SIDHost/issues). Say which
tune (its HVSC path and song number), your machine (C64 or C128, PAL or NTSC, and an
Ultimate or other replacement board if you use one), and your TeensyROM firmware
version. A photo of the `F8` Stats screen while the tune plays helps the most.

## For developers

### Layout

| Path | What |
|---|---|
| `host/` | The host sketch: `SIDHost.ino`, the emulated machine (`SidMachine`), the bus player (`SidBus.h`) and the vendored chip cores. Flat, because the core's `--host-sketch` overlay does not descend into directories. |
| `stub/` | The C64 half: an 8 KB cartridge (ACME). Its header, `host/SIDHostStub.bin.h`, is committed. |
| `tests/` | The native harness and its tests. Plain C++17, no Arduino. |
| `tools/` | `build-host.mjs`, `build-stub.mjs`, the HVSC corpus checker and its README. |
| `media/` | The pictures in this README. |

The emulator uses the MOS 6502 and 6526 cores from floooh's chips (zlib). The real C64
runs only a small cartridge stub, with interrupts off; the host scans its keyboard and
draws its screen while the C64 is held for the SID writes.

### Building

The host is overlaid onto the TeensyROM core's minimal sketch and includes its `Common/`
headers (`ISRs.c`, `DMAControl.c`, `VMRegistry.h` and others), so a build needs a core
checkout. `CORE_PIN` names the core commit this was last verified against; the host
carries that commit's bus timing.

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
