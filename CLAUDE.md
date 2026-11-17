# CLAUDE.md

Guidance for Claude Code in this repository. Start with [README.md](README.md).

The SID host is a TeensyROM+ extension host: an image that runs in place of the core
firmware's main image, built by overlaying `host/` onto a core checkout's minimal
sketch. It inherits the core's PHI2 interrupt, DMA engine and constraints, so the core's
`docs/Architecture/Constraints.md` applies here in full. Read it before changing anything
in `host/`.

## Gates

| Gate | When |
|---|---|
| `npm test` | always: the native harness (`tests/sidhost_harness.cpp`) and its tests |
| `npm run build:stub` | a change under `stub/`; commit the regenerated `host/SIDHostStub.bin.h` |
| `npm run build:host -- --out <dir>` | any change under `host/`; show the memory report |

`build:host` needs `TR_CORE` pointing at a core checkout at the commit in `CORE_PIN`.
Building against a different core commit is a different test. When the core side
changes, update `CORE_PIN` in the same commit as the host change that needs it.

## Rules that bite hardest

- **The bus snoops are on the PHI2 path.** `SidBus.h` and `SidCapBus.h` run on every
  bus cycle while the C64 is held. They are `FASTRUN`; nothing in them touches flash,
  SD or anything slow. A change there gets a `high` review.
- **The emulator is checked, not trusted.** `SidMachine` is compared against siddump
  over HVSC (`tools/corpus-check.mjs`) and against real-6510 bus captures
  (`sidhost_harness --compare`). A change to timing or the PSID driver reruns the
  comparison that covers it.
- **Memory.** The host's ITCM, DTCM and RAM2 are budgeted by the core's linker files.
  Thread-mode code is `FLASHMEM` unless measured otherwise. RAM2 buffers stay below
  the fail-record base.
- **Vendored cores** (`m6502.h`, `m6526.h`) keep their zlib headers. Local changes to
  them are marked as such.
- **Core changes** (the menu's launch key, anything outside this repo) belong in the
  core repository on their own branch, not here.

## Workflow

- Commits say why, not what, with an area prefix: `firmware:`, `test:`, `tools:`,
  `docs:`, `c64:`. One concern per commit. No Co-Authored-By trailer.
- Show the commit message and the staged files before committing; wait for approval.
- Never push without asking.
- No builds, flashing or board work without the go-ahead in the session. Say which
  board gets which image. Before any serial or flash command, check the port is free.
- Preserve each file's line endings.
- Comments say only what the code cannot: an external constraint, or why something
  that looks wrong is right.
- American English in code, comments and docs.
- Never write port names, hosts, IP addresses or board serial numbers into a
  committed file.
