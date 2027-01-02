// SPDX-License-Identifier: MIT
// The SID host's emulated machine (host/), driven through its
// native harness with a PSID built here: the driver calls init and play at the
// rate the header asks for, writes are recorded with their cycles, and the
// header rules from SID_file_format.txt are enforced.
import test, { after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import crypto from 'node:crypto';

import { commandExists } from '../tools/lib/commands.mjs';

const HOST_DIR = path.join(import.meta.dirname, '..', 'host');
const HARNESS_SOURCE = path.join(import.meta.dirname, 'sidhost_harness.cpp');

const NOT_CI = ['', '0', 'false'];
const inCi = !NOT_CI.includes(process.env.CI ?? '');
const skip = !commandExists('c++') && !inCi && 'c++ is not on PATH';

// One directory for the built harness and every PSID the tests write, gone when they are done.
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'sidhost-'));
after(() => fs.rmSync(dir, { recursive: true, force: true }));

let harnessPath;
function harness() {
  if (harnessPath) return harnessPath;
  harnessPath = path.join(dir, 'harness');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', harnessPath,
    HARNESS_SOURCE, path.join(HOST_DIR, 'SidMachine.cpp'), path.join(HOST_DIR, 'SidSynth.cpp'), path.join(HOST_DIR, 'SidLength.cpp'),
    path.join(HOST_DIR, 'SidSilence.cpp'), path.join(HOST_DIR, 'SidSongEnd.cpp'), path.join(HOST_DIR, 'SidStil.cpp'),
    path.join(HOST_DIR, 'SidCanvas.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  return harnessPath;
}

// A PSID v2 whose init stores the song number and sets the volume, and whose
// play counts calls into $D400 and echoes the song into $D401.
// initCode and playCode, up to 16 and 32 bytes, replace the counter's init and play.
function makePsid({ magic = 'PSID', load = 0x1000, loadInHeader = true, speed = 0b10, songs = 2, play = load + 0x10, init = load, kernalExit = false, sid2 = 0, initCode = null, playCode = null, moreCode = [] } = {}) {
  const header = Buffer.alloc(0x7C);
  header.write(magic, 0, 'latin1');
  header.writeUInt16BE(sid2 ? 3 : 2, 4);
  if (sid2) header[0x7A] = sid2;             // v3: the second SID's address, middle byte of $Dxx0
  header.writeUInt16BE(0x7C, 6);
  header.writeUInt16BE(loadInHeader ? load : 0, 8);
  header.writeUInt16BE(init, 0x0A);
  header.writeUInt16BE(play, 0x0C);
  header.writeUInt16BE(songs, 0x0E);
  header.writeUInt16BE(1, 0x10);
  header.writeUInt32BE(speed, 0x12);
  header.write('Counter', 0x16, 'latin1');
  header.write('Test', 0x36, 'latin1');
  header.write('2026', 0x56, 'latin1');
  header.writeUInt16BE(0x0004, 0x76); // PAL
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const song = load + 0x30, count = load + 0x31;
  const code = Buffer.alloc(0x32 + moreCode.length, 0xEA);  // moreCode from load + $32
  Buffer.from([
    0x8D, lo(song), hi(song),        // init: STA song
    0xA9, 0x0F, 0x8D, 0x18, 0xD4,    //       LDA #$0F  STA $D418
    0xA9, 0x00, 0x8D, lo(count), hi(count), // LDA #0  STA count
    0x60,                            //       RTS
  ]).copy(code, 0);
  Buffer.from([
    0xEE, lo(count), hi(count),      // play: INC count
    0xAD, lo(count), hi(count), 0x8D, 0x00, 0xD4, // LDA count  STA $D400
    0xAD, lo(song), hi(song), 0x8D, 0x01, 0xD4,   // LDA song   STA $D401
    ...(kernalExit ? [0x4C, 0x31, 0xEA] : [0x60]), //  JMP $EA31, as a ripped IRQ handler does, or RTS
  ]).copy(code, 0x10);
  if (initCode) Buffer.from(initCode).copy(code, 0);
  if (playCode) Buffer.from(playCode).copy(code, 0x10);
  code[0x30] = 0; code[0x31] = 0;    // song, count
  Buffer.from(moreCode).copy(code, 0x32);
  const prefix = loadInHeader ? Buffer.alloc(0) : Buffer.from([lo(load), hi(load)]);
  const file = path.join(dir, `t${Math.random().toString(36).slice(2)}.sid`);
  fs.writeFileSync(file, Buffer.concat([header, prefix, code]));
  return file;
}

function run(file, args) {
  const ran = spawnSync(harness(), [file, ...args], { encoding: 'utf8' });
  const lines = ran.stdout.split(/\r?\n/).filter(Boolean);
  return { status: ran.status, header: lines[0], rows: lines.filter((l) => !l.startsWith('#')).map((l) => l.split(' ').slice(1).map((h) => parseInt(h, 16))), notes: lines.filter((l) => l.startsWith('#')) };
}

test('the header is parsed and echoed; a VBI song is called once per frame', { skip }, () => {
  harness();
  const got = run(makePsid(), ['-n', '50']);
  assert.equal(got.status, 0);
  assert.equal(got.header, '# PSID v2 load $1000-$1031 init $1000 play $1010 songs 2 start 1 clock PAL speed VBI driver $0400 rows calls');
  assert.equal(got.rows.length, 50);
  got.rows.forEach((regs, i) => {
    assert.equal(regs[0], i + 1, `row ${i} counts the calls`);
    assert.equal(regs[1], 0, 'song 0');
    assert.equal(regs[0x18], 0x0F, 'init set the volume');
  });
  // Rows per frame: exactly one call lands in each frame after init.
  const frames = run(makePsid(), ['-n', '40', '--rows', 'frames']);
  frames.rows.forEach((regs, i) => assert.equal(regs[0], i, `frame ${i}`));
});

test('a CIA-speed song runs from the 60 Hz timer the format description names', { skip }, () => {
  harness();
  const got = run(makePsid(), ['-a', '1', '-n', '50', '--rows', 'frames']);
  assert.match(got.header, / speed CIA /);
  assert.equal(got.rows[49][1], 1, 'song 1');
  // 49 PAL frames = 963,144 cycles; a 0x4026-cycle timer fires 58 times in them.
  assert.ok(got.rows[49][0] >= 57 && got.rows[49][0] <= 59, `calls after 49 frames: ${got.rows[49][0]}`);
});

test('play is called with A = 0 and the Z flag set, as siddump and libsidplayfp call it', { skip }, () => {
  harness();
  // Play stores A into $D402, and the Z flag into $D403 (1 when set).
  const file = makePsid({ playCode: [0x08, 0x8D, 0x02, 0xD4, 0x68, 0x29, 0x02, 0x4A, 0x8D, 0x03, 0xD4, 0x60] });
  const got = run(file, ['-n', '5']);
  assert.equal(got.status, 0);
  got.rows.forEach((regs, i) => assert.deepEqual([regs[2], regs[3]], [0, 1], `call ${i}`));
});

test('an embedded load address is honored and the driver moves off a page the tune uses', { skip }, () => {
  harness();
  const got = run(makePsid({ load: 0x0400, loadInHeader: false }), ['-n', '3']);
  assert.equal(got.status, 0);
  assert.match(got.header, /load \$0400-\$0431 init \$0400 play \$0410 .* driver \$0500 /);
  assert.deepEqual(got.rows.map((r) => r[0]), [1, 2, 3]);
});

test('a play routine that leaves through the KERNAL exit still counts and unwinds', { skip }, () => {
  harness();
  const got = run(makePsid({ kernalExit: true }), ['-n', '50']);
  assert.equal(got.status, 0);
  assert.equal(got.rows.length, 50, got.notes.join('; '));
  got.rows.forEach((regs, i) => assert.equal(regs[0], i + 1, `row ${i}`));
});

test('a tune\'s own IRQ handler that leaves through the KERNAL reads $DC0D there, as on a C64', { skip }, () => {
  harness();
  // play 0: init points $0314 at a handler that counts into $D400 and jumps into the KERNAL's
  // IRQ body without acknowledging CIA 1. Each entry the real KERNAL has, $EA31, $EA34 and
  // $EA7B, reaches its $DC0D read, so the timer interrupts once a period, not again at once.
  const handler = 0x1010, count = 0x1031;
  for (const exit of [0xEA31, 0xEA34, 0xEA7B]) {
    const file = makePsid({ play: 0, speed: 0b11,
      initCode: [0xA9, handler & 0xFF, 0x8D, 0x14, 0x03, 0xA9, handler >> 8, 0x8D, 0x15, 0x03, 0x60],
      playCode: [0xEE, count & 0xFF, count >> 8, 0xAD, count & 0xFF, count >> 8, 0x8D, 0x00, 0xD4,
        0x4C, exit & 0xFF, exit >> 8] });
    const ran = spawnSync(harness(), [file, '-n', '50', '--rows', 'frames', '--trace'], { encoding: 'utf8' });
    assert.equal(ran.status, 0, ran.stdout + ran.stderr);
    const writes = ran.stdout.split(/\r?\n/).filter((l) => / d400 /i.test(l)).length;
    assert.ok(writes >= 40 && writes <= 80, `exit $${exit.toString(16)}: ${writes} writes in 50 frames`);
  }
});

test('each chip starts at volume 15, as libsidplayfp resets it, and at 0, as a reset leaves it, with --no-volume-preset', { skip }, () => {
  harness();
  // Init only stores the song: the tune never sets the volume.
  const quiet = makePsid({ initCode: [0x8D, 0x30, 0x10, 0x60] });
  const got = traceOf(quiet, ['-n', '3']);
  assert.equal(got.status, 0, got.stderr);
  assert.deepEqual(got.writes[0], [0, 0xD418, 0x0F], 'the first write, at cycle 0');
  assert.equal(got.writes.filter((w) => (w[1] & 0x1F) === 0x18).length, 1);
  assert.deepEqual(traceOf(quiet, ['-n', '3', '--no-volume-preset']).writes, got.writes.slice(1));
  assert.equal(run(quiet, ['-n', '3']).rows[2][0x18], 0x0F);
  assert.equal(run(quiet, ['-n', '3', '--no-volume-preset']).rows[2][0x18], 0x00);
  // A second chip gets its own, and an RSID booted on the C64 ROMs starts the same way.
  const two = traceOf(makePsid({ initCode: [0x8D, 0x30, 0x10, 0x60], sid2: 0x42 }), ['-n', '1']);
  assert.deepEqual(two.writes.slice(0, 2), [[0, 0xD418, 0x0F], [0, 0xD438, 0x0F]]);
  const rsid = makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x60] });
  assert.deepEqual(traceOf(rsid, ['-n', '2', '--roms', makeRoms({ name: 'presetRoms' })]).writes, [[0, 0xD418, 0x0F]]);
  // A capture starts from a reset, so --write-cap and --compare leave it out.
  const cap = path.join(dir, 'preset.cap');
  assert.equal(spawnSync(harness(), [quiet, '-n', '10', '--write-cap', cap], { encoding: 'utf8' }).status, 0);
  const capped = spawnSync(harness(), [quiet, '--compare', cap], { encoding: 'utf8' }).stdout;
  assert.match(capped, /^# compare: play calls \d+ calls (\d+) exact \1 /m, capped);
});

test('the trace lists every SID write with its cycle, in order', { skip }, () => {
  harness();
  const ran = spawnSync(harness(), [makePsid(), '-n', '2', '--trace', '--no-volume-preset'], { encoding: 'utf8' });
  const writes = ran.stdout.split(/\r?\n/).filter((l) => l && !l.startsWith('#')).map((l) => l.split(' '));
  assert.ok(writes.length >= 3, ran.stdout);
  assert.deepEqual(writes[0].slice(1), ['D418', '0F'], 'init writes the volume first');
  const cycles = writes.map((w) => Number(w[0]));
  assert.ok(cycles.every((c, i) => i === 0 || c > cycles[i - 1]), 'cycles increase');
  const playWrites = writes.slice(1);
  assert.deepEqual(playWrites.slice(0, 2).map((w) => w[1]), ['D400', 'D401']);
  assert.ok(cycles[1] >= 19656 && cycles[1] < 2 * 19656, `first play write lands in the second frame: ${cycles[1]}`);
});

// 50 frames with --trace: the SID writes, and the cycles the idle skip saved.
function idleTrace(file, args) {
  const out = spawnSync(harness(), [file, '-n', '50', '--trace', ...args], { encoding: 'utf8' }).stdout;
  const skipped = Number(/^# (\d+) idle cycles skipped$/m.exec(out)?.[1]);
  const untouched = Number(/^# (\d+) CIA cycles left untouched$/m.exec(out)?.[1]);
  return { writes: out.split(/\r?\n/).filter((l) => l && !l.startsWith('#')), skipped, untouched };
}

test('skipping the idle loop moves no SID write by a cycle, on the raster and on the CIA timer', { skip }, () => {
  harness();
  const file = makePsid();
  for (const song of ['0', '1']) {
    const fast = idleTrace(file, ['-a', song]);
    const slow = idleTrace(file, ['-a', song, '--no-fast-idle']);
    assert.ok(fast.writes.length > 50, `song ${song}: ${fast.writes.length} writes`);
    assert.ok(fast.skipped > 0, `song ${song}: the fast run skipped nothing`);
    assert.equal(slow.skipped, 0, `song ${song}`);
    assert.deepEqual(fast.writes, slow.writes, `song ${song}`);
  }
});

test('an interrupt line held where the CPU ignores it does not stop the idle skip', { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const more = 0x1032, count = 0x1031;
  // Code blocks placed one after another from 'more'; each block gets every block's address.
  const layout = (...blocks) => {
    const at = [];
    blocks.reduce((a, b) => { at.push(a); return a + b([]).length; }, more);
    return blocks.flatMap((b) => b(at));
  };
  // CIA 2 timer A, $4000 cycles, as an NMI through the KERNAL's $0318.
  const nmiSetup = (handler) => [0xA9, 0x00, 0x8D, 0x04, 0xDD, 0xA9, 0x40, 0x8D, 0x05, 0xDD,
    0xA9, lo(handler), 0x8D, 0x18, 0x03, 0xA9, hi(handler), 0x8D, 0x19, 0x03,
    0xA9, 0x81, 0x8D, 0x0D, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD];
  const cases = {
    // The NMI handler writes once and never reads $DD0D, so the line stays low after its
    // edge; play goes on every frame.
    'held NMI': makePsid({ initCode: [0x4C, lo(more), hi(more)], moreCode: layout(
      (at) => [0x8D, 0x30, 0x10, 0xA9, 0x0F, 0x8D, 0x18, 0xD4, ...nmiSetup(at[1]), 0x60],
      () => [0x48, 0xA9, 0x55, 0x8D, 0x02, 0xD4, 0x68, 0x40]) }),
    // play 0: the tune's IRQ handler sets I in the stacked flags and leaves through $EA81
    // without reading $DC0D, so CIA 1 holds the IRQ under SEI from then on; a CIA 2 NMI
    // that is acknowledged keeps writing.
    'held IRQ under SEI': makePsid({ play: 0, speed: 0b11, initCode: [0x4C, lo(more), hi(more)], moreCode: layout(
      (at) => [0xA9, lo(at[1]), 0x8D, 0x14, 0x03, 0xA9, hi(at[1]), 0x8D, 0x15, 0x03, ...nmiSetup(at[2]), 0x60],
      () => [0xBA, 0xBD, 0x04, 0x01, 0x09, 0x04, 0x9D, 0x04, 0x01, 0x4C, 0x81, 0xEA],
      () => [0x48, 0xEE, lo(count), hi(count), 0xAD, lo(count), hi(count), 0x8D, 0x00, 0xD4, 0xAD, 0x0D, 0xDD, 0x68, 0x40]) }),
  };
  for (const [name, file] of Object.entries(cases)) {
    const fast = idleTrace(file, []), slow = idleTrace(file, ['--no-fast-idle']);
    assert.ok(fast.writes.length > 40, `${name}: ${fast.writes.length} writes`);
    assert.ok(fast.skipped > 40 * 19656, `${name}: only ${fast.skipped} cycles skipped in 50 frames`);
    assert.deepEqual(fast.writes, slow.writes, name);
  }
});

test("a loop of the tune's own that repeats unchanged is skipped, and one that reads a counter is not", { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const more = 0x1032, count = 0x1031;
  // init jumps here and never returns: the driver's SEI holds unless the code clears it. Each
  // loop starts at 'top', its JMP back included; 'bump' writes count + 1 to $D402.
  const bump = [0xEE, lo(count), hi(count), 0xAD, lo(count), hi(count), 0x8D, 0x02, 0xD4];
  const tail = (top) => [...bump, 0x4C, lo(top), hi(top)];
  const own = (setup, loop) => {
    const top = more + 5 + setup.length;
    return makePsid({ initCode: [0x4C, lo(more), hi(more)], ...loop.psid,
      moreCode: [0xA9, 0x0F, 0x8D, 0x18, 0xD4, ...setup, ...loop.code(top)] });
  };
  // CIA 2 timer A counting $4000 cycles, its interrupt off.
  const ciaTimer = [0xA9, 0x00, 0x8D, 0x04, 0xDD, 0xA9, 0x40, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD];
  // Waits for a read to reach a value and then to leave it; a write each time round.
  const edge = (read, cmp, until, away) => ({ code: (top) => [...read, ...cmp, until, 0xF9, ...bump,
    ...read, ...cmp, away, 0xF9, 0x4C, lo(top), hi(top)] });
  const cases = {
    // Play writes every frame; between the interrupts the CPU sits in JMP *.
    'JMP *': [own([0x58], { code: (top) => [0x4C, lo(top), hi(top)] }), 40],
    // Play sets a flag that the main loop waits for and clears.
    'RAM flag': [own([0x58], { psid: { playCode: [0xA9, 0x01, 0x85, 0xFB, 0x60] },
      code: (top) => [0xA5, 0xFB, 0xF0, 0xFC, 0xA9, 0x00, 0x85, 0xFB, ...tail(top)] }), 40],
    // CIA 2's underflow flag, polled with its interrupt off.
    '$DD0D poll': [own(ciaTimer, { code: (top) => [0xAD, 0x0D, 0xDD, 0x29, 0x01, 0xF0, 0xF9, ...tail(top)] }), 40],
    // The raster latch, polled and acknowledged; a CIA-speed song, so the raster interrupt is off.
    '$D019 poll': [own([], { psid: { speed: 0b11 }, code: (top) => [0xAD, 0x19, 0xD0, 0x4A, 0x90, 0xFA, 0xA9, 0x01, 0x8D, 0x19, 0xD0, ...tail(top)] }), 40],
    // A raster line: the value changes at the end of each line, so only part of each is skipped.
    '$D012 poll': [own([], edge([0xAD, 0x12, 0xD0], [0xC9, 0x80], 0xD0, 0xF0)), 25],
    // A CIA timer and OSC3 change every cycle, and a counter in memory every iteration: never
    // skipped, and the writes stay where they were.
    'CIA timer poll': [own(ciaTimer, edge([0xAD, 0x05, 0xDD], [0xC9, 0x20], 0xD0, 0xF0)), 0],
    'OSC3 poll': [own([0xA9, 0x10, 0x8D, 0x0F, 0xD4, 0xA9, 0x21, 0x8D, 0x12, 0xD4],
      edge([0xAD, 0x1B, 0xD4], [0xC9, 0xF0], 0x90, 0xB0)), 0],
    'memory counter': [own([], { code: (top) => [0xE6, 0xFB, 0xD0, 0xFC, ...tail(top)] }), 0],
    // A VIC register and color RAM counted up in a loop that changes nothing else; play writes
    // the count to the SID.
    'VIC counter': [own([0x58], { psid: { playCode: [0xAD, 0x21, 0xD0, 0x8D, 0x02, 0xD4, 0x60] },
      code: (top) => [0xEE, 0x21, 0xD0, 0x4C, top & 0xFF, top >> 8] }), 0],
    'color RAM counter': [own([0x58], { psid: { playCode: [0xAD, 0x00, 0xD8, 0x8D, 0x02, 0xD4, 0x60] },
      code: (top) => [0xEE, 0x00, 0xD8, 0x4C, top & 0xFF, top >> 8] }), 0],
  };
  for (const [name, [file, frames]] of Object.entries(cases)) {
    const fast = idleTrace(file, []), slow = idleTrace(file, ['--no-fast-idle']);
    assert.ok(fast.writes.length > 40, `${name}: ${fast.writes.length} writes`);
    assert.ok(fast.skipped >= frames * 19656, `${name}: only ${fast.skipped} cycles skipped in 50 frames`);
    assert.deepEqual(fast.writes, slow.writes, name);
  }
});

test("a loop the tune comes back to between the driver's idles is followed again each time", { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const count = 0x1031, more = 0x1032;
  // Every eighth play call waits in a loop of its own for two raster latches, about two frames,
  // then returns to the driver's idle. 'busy' adds a memory write to the poll, so that loop never
  // repeats unchanged: the difference in cycles skipped is the loop's alone.
  const tune = (busy) => {
    const poll = [0xAD, 0x19, 0xD0, ...busy, 0x4A];
    const wait = [...poll, 0x90, 0x100 - (poll.length + 2), 0xA9, 0x01, 0x8D, 0x19, 0xD0, 0xCA];
    const loop = [...wait, 0xD0, 0x100 - (wait.length + 2)];
    return makePsid({ speed: 0b11, playCode: [0x4C, lo(more), hi(more)], moreCode: [
      0xEE, lo(count), hi(count), 0xAD, lo(count), hi(count), 0x8D, 0x02, 0xD4,
      0x29, 0x07, 0xD0, 2 + loop.length, 0xA2, 0x02, ...loop, 0x60] });
  };
  const runs = {};
  for (const [name, busy] of [['steady', []], ['busy', [0xE6, 0xFB]]]) {
    const file = tune(busy);
    const fast = idleTrace(file, []), slow = idleTrace(file, ['--no-fast-idle']);
    assert.ok(fast.writes.length > 30, `${name}: ${fast.writes.length} writes`);
    assert.deepEqual(fast.writes, slow.writes, name);
    runs[name] = fast;
  }
  // About five waits in 50 frames, each followed once the CPU has been away from the idle a while
  // and skipped up to its latch: well over the one wait a single start would give.
  const gained = runs.steady.skipped - runs.busy.skipped;
  assert.ok(gained >= 3 * 10000, `the waits gained only ${gained} cycles`);
});

test('a counted loop is skipped up to its last iteration, and one whose body uses the count is not', { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const more = 0x1032, count = 0x1031, table = 0x1800;
  const bump = [0xEE, lo(count), hi(count), 0xAD, lo(count), hi(count), 0x8D, 0x02, 0xD4];
  // As in the steady-loop test: init jumps here and never returns; the loop runs from 'top'.
  const own = (setup, loop, psid = {}) => {
    const top = more + 5 + setup.length;
    return makePsid({ initCode: [0x4C, lo(more), hi(more)], ...psid,
      moreCode: [0xA9, 0x0F, 0x8D, 0x18, 0xD4, ...setup, ...loop(top)] });
  };
  // Loads the count, runs the count op and branch alone, then writes.
  const delay = (load, n, count, branch) => (top) => [load, n, count, branch, 0xFD, ...bump, 0x4C, lo(top), hi(top)];
  // Poranek_Piernika's loop: A and $FC shift out to 0 in eight iterations, then only Y moves.
  // $FC goes to the SID after it.
  const shifts = (top) => [0xA9, 0xA5, 0x85, 0xFC, 0xA0, 0x00, 0x4A, 0x66, 0xFC, 0x88, 0xD0, 0xFA,
    0xA5, 0xFC, 0x8D, 0x03, 0xD4, ...bump, 0x4C, lo(top), hi(top)];
  // ORA table,X counted down from $40: nothing changes until X reaches 3, whose entry the setup
  // made $55, so a skip on the count alone would leave it out of A, which goes to the SID.
  const indexed = (top) => [0xA9, 0x00, 0xA2, 0x40, 0x1D, lo(table), hi(table), 0xCA, 0xD0, 0xFA,
    0x8D, 0x03, 0xD4, ...bump, 0x4C, lo(top), hi(top)];
  // X counted down from $FF: BMI skips the ORA while the count is negative, then the ORA sets A,
  // which goes to the SID, so a skip on the count alone would leave A at 0.
  const signed = (top) => [0xA9, 0x00, 0xA2, 0xFF, 0x30, 0x02, 0x09, 0x01, 0xCA, 0xD0, 0xF9,
    0x8D, 0x03, 0xD4, ...bump, 0x4C, lo(top), hi(top)];
  // Y stepped in a body counted on X: Y goes to the SID, so a skip on X alone would leave it short.
  const both = (top) => [0xA0, 0x00, 0xA2, 0x40, 0xC8, 0xCA, 0xD0, 0xFC,
    0x8C, 0x03, 0xD4, ...bump, 0x4C, lo(top), hi(top)];
  // As 'indexed', but the loop reads the table at its first entry, and every play call flips that
  // ORA between absolute and absolute,X: a scan made before a flip must not answer after it.
  const flipSetup = [0x58, 0xA9, 0x55, 0x8D, lo(table + 3), hi(table + 3)];
  const ora = more + 5 + flipSetup.length + 4;
  const flipped = (top) => [0xA9, 0x00, 0xA2, 0x40, 0x0D, lo(table), hi(table), 0xCA, 0xD0, 0xFA,
    0x8D, 0x03, 0xD4, ...bump, 0x4C, lo(top), hi(top)];
  const flip = { playCode: [0xAD, lo(ora), hi(ora), 0x49, 0x10, 0x8D, lo(ora), hi(ora), 0x60] };
  const cases = {
    'DEX BNE': [own([0x58], delay(0xA2, 0x80, 0xCA, 0xD0)), 40],
    'DEX BNE from 0': [own([0x58], delay(0xA2, 0x00, 0xCA, 0xD0)), 40],
    'DEX BNE from 1': [own([0x58], delay(0xA2, 0x01, 0xCA, 0xD0)), 0],
    'DEX BNE from 2': [own([0x58], delay(0xA2, 0x02, 0xCA, 0xD0)), 1],
    'INY BNE': [own([0x58], delay(0xA0, 0x80, 0xC8, 0xD0)), 40],
    'DEY BPL': [own([0x58], delay(0xA0, 0x7F, 0x88, 0x10)), 40],
    'INX BMI': [own([0x58], delay(0xA2, 0x80, 0xE8, 0x30)), 40],
    // The count op at $10FD: the branch's target is a page back from the instruction after it.
    'DEX BNE across a page': [own([0x58, ...Array(0x10FB - (more + 6)).fill(0xEA)], delay(0xA2, 0x80, 0xCA, 0xD0)), 40],
    'counted body': [own([0x58], shifts), 40],
    'body indexed by the count': [own([0x58, 0xA9, 0x55, 0x8D, lo(table + 3), hi(table + 3)], indexed), 0],
    'body branching on the count': [own([0x58], signed), 0],
    'body stepping the other register': [own([0x58], both), 0],
    'body rewritten between visits': [own(flipSetup, flipped, flip), 5],
  };
  for (const [name, [file, frames]] of Object.entries(cases)) {
    const fast = idleTrace(file, []), slow = idleTrace(file, ['--no-fast-idle']);
    assert.ok(fast.writes.length > 40, `${name}: ${fast.writes.length} writes`);
    assert.deepEqual(fast.writes, slow.writes, name);
    // Counted without badlines: a badline's stall is skipped in any loop.
    const { skipped } = idleTrace(file, ['--no-badlines']);
    assert.ok(skipped >= frames * 19656, `${name}: only ${skipped} cycles skipped in 50 frames`);
    if (!frames) assert.ok(skipped < 19656, `${name}: ${skipped} cycles skipped in 50 frames`);
  }

  // Loops inside a play call, too short for the CPU to have left the driver's idle long enough
  // for the loop following to start on its own: the plain delay and Poranek_Piernika's shift, both
  // counted down from 200, are skipped all the same. 'busy' reads the count in its body (TXA), so
  // it is neither.
  const runs = {};
  for (const [name, wait] of [['delay', [0xA2, 0xC8, 0xCA, 0xD0, 0xFD]], ['busy', [0xA2, 0xC8, 0x8A, 0xCA, 0xD0, 0xFC]],
    ['shift', [0xA9, 0xA5, 0x85, 0xFC, 0xA0, 0xC8, 0x4A, 0x66, 0xFC, 0x88, 0xD0, 0xFA]]]) {
    const file = makePsid({ playCode: [...wait, ...bump, 0x60] });
    const fast = idleTrace(file, []), slow = idleTrace(file, ['--no-fast-idle']);
    assert.ok(fast.writes.length > 40, `${name}: ${fast.writes.length} writes`);
    assert.deepEqual(fast.writes, slow.writes, name);
    runs[name] = fast;
  }
  // Cycles ticked a frame, against the loops' own 1,000 (delay), 1,400 (busy) and 2,400 (shift).
  const ticked = Object.fromEntries(Object.entries(runs).map(([name, r]) => [name, (50 * 19656 - r.skipped) / 50]));
  assert.ok(ticked.busy > 1400, `busy: ${ticked.busy} cycles ticked a frame`);
  assert.ok(ticked.delay < 300, `delay: ${ticked.delay} cycles ticked a frame`);
  assert.ok(ticked.shift < 600, `shift: ${ticked.shift} cycles ticked a frame`);
});

// The --calls listing: F <frame> <startCycle> <calls> <writes>, C <at> <span> <count>, W <offset> <addr> <value>.
function callWrites(out) {
  const got = [];
  let start = 0, at = 0;
  for (const l of out.split(/\r?\n/)) {
    const f = l.split(' ');
    if (f[0] === 'F') start = Number(f[2]);
    else if (f[0] === 'C') at = start + Number(f[1]);
    else if (f[0] === 'W') got.push(`${at + Number(f[1])} ${f[2]} ${f[3]}`);
  }
  return got;
}

test('the bus calls replay every traced write on its cycle, in order, and a long gap starts a new call', { skip }, () => {
  harness();
  for (const song of ['0', '1']) {
    const file = makePsid();
    const trace = spawnSync(harness(), [file, '-a', song, '-n', '50', '--trace', '--no-volume-preset'], { encoding: 'utf8' }).stdout
      .split(/\r?\n/).filter((l) => l && !l.startsWith('#'));
    for (const gap of ['0', '7', '8', '64']) {
      const out = spawnSync(harness(), [file, '-a', song, '-n', '50', '--calls', '--max-gap', gap, '--no-volume-preset'], { encoding: 'utf8' }).stdout;
      assert.deepEqual(callWrites(out), trace, `song ${song} gap ${gap}`);
      // Play stores $D400 and then $D401 8 cycles later (LDA abs, STA abs): one call when the gap allows 8.
      const calls = out.split(/\r?\n/).filter((l) => l.startsWith('C ')).map((l) => l.split(' ').map(Number));
      const play = calls.slice(1);
      assert.ok(play.length > 0, `song ${song} gap ${gap}`);
      if (Number(gap) >= 8) play.forEach((c) => assert.deepEqual([c[2], c[3]], [8, 2], `song ${song} gap ${gap}: ${c}`));
      else play.forEach((c) => assert.deepEqual([c[2], c[3]], [0, 1], `song ${song} gap ${gap}: ${c}`));
      const frames = out.split(/\r?\n/).filter((l) => l.startsWith('F ')).map((l) => l.split(' ').map(Number));
      assert.deepEqual(frames.map((f) => f[1]), frames.map((_, i) => i), 'frames come out in order through both slots');
      assert.ok(frames.every((f, i) => f[2] === 19656 * i), 'each frame starts a PAL frame after the last');
    }
  }
});

test('a call ends at the frame end and at the span cap, and a full slot drops the rest of its frame', { skip }, () => {
  harness();
  const file = makePsid();
  const lines = (args) => spawnSync(harness(), [file, ...args, '--no-volume-preset'], { encoding: 'utf8' }).stdout.split(/\r?\n/);
  const parse = (out) => out.filter((l) => /^[FC] /.test(l)).map((l) => l.split(' ').map((v, i) => (i ? Number(v) : v)));
  for (const song of ['0', '1']) {
    const trace = lines(['-a', song, '-n', '50', '--trace']).filter((l) => l && !l.startsWith('#'));
    // No gap or span limit: the frame end is the only cut, so each frame is one call that stays inside it.
    const whole = lines(['-a', song, '-n', '50', '--calls', '--max-gap', '1000000', '--max-span', '1000000']);
    assert.deepEqual(callWrites(whole.join('\n')), trace, `song ${song}, frame cuts only`);
    for (const f of parse(whole).filter((r) => r[0] === 'F')) assert.ok(f[3] <= 1, `song ${song}: frame ${f[1]} has ${f[3]} calls`);
    for (const c of parse(whole).filter((r) => r[0] === 'C')) assert.ok(c[1] + c[2] < 19656, `song ${song}: call ${c} crosses the frame end`);
    // Play's two stores are 8 cycles apart: a 7-cycle cap splits them, an 8-cycle cap keeps them together.
    for (const [cap, span, count] of [[7, 0, 1], [8, 8, 2]]) {
      const out = lines(['-a', song, '-n', '50', '--calls', '--max-gap', '1000000', '--max-span', String(cap)]);
      assert.deepEqual(callWrites(out.join('\n')), trace, `song ${song} span ${cap}`);
      const play = parse(out).filter((r) => r[0] === 'C').slice(1);
      play.forEach((c) => assert.deepEqual([c[2], c[3]], [span, count], `song ${song} span ${cap}: ${c}`));
    }
  }
  // One write a slot: every play frame overflows, keeps its first write, and says so.
  const small = lines(['-n', '10', '--calls', '--slot-writes', '1']);
  const frames = parse(small).filter((r) => r[0] === 'F');
  assert.ok(frames.slice(1).every((f) => f[4] === 1 && f[5] === 1), small.join('\n'));
  assert.match(small.join('\n'), /overflowed frames 9\b/);
  assert.deepEqual(small.filter((l) => l.startsWith('W ')).slice(1).map((l) => l.split(' ')[2]), Array(9).fill('D400'));
});

test('a second SID at $DFE0 does not take the driver marker for one of its writes', { skip }, () => {
  harness();
  const got = run(makePsid({ sid2: 0xFE }), ['-n', '3']);
  assert.equal(got.status, 0);
  assert.match(got.header, / rows calls$/);
  assert.deepEqual(got.rows.map((r) => r[0]), [1, 2, 3], got.notes.join('; '));
  const trace = spawnSync(harness(), [makePsid({ sid2: 0xFE }), '-n', '2', '--trace'], { encoding: 'utf8' }).stdout;
  assert.ok(!/ DFFF /.test(trace), 'the marker store is not a recorded write');
});

test('the native start, the prologue a real C64 runs in a capture, gives the same calls as the emulated setup', { skip }, () => {
  harness();
  const file = makePsid();
  for (const song of ['0', '1']) {
    const writes = (extra) => spawnSync(harness(), [file, '-a', song, '-n', '50', '--calls', ...extra, '--no-volume-preset'], { encoding: 'utf8' }).stdout
      .split(/\r?\n/).filter((l) => l.startsWith('W '));
    const plain = writes([]);
    assert.ok(plain.length > 50, `song ${song}`);
    // The prologue waits for raster line $FA, so a CIA song's timer starts that much
    // later and the native run can end a call or two short; up to there they agree.
    for (const extra of [['--native'], ['--native', '--blank']]) {
      const native = writes(extra);
      assert.ok(native.length >= plain.length - 4, `song ${song} ${extra}: ${native.length} of ${plain.length} writes`);
      assert.deepEqual(native, plain.slice(0, native.length), `song ${song} ${extra}`);
    }
  }
});

// A capture file: 32-byte header (magic, version, flags, song, count, cycles), then
// 8-byte records (cycle, address, value, pad), little-endian.
function compare(sid, cap) {
  const out = spawnSync(harness(), [sid, '--compare', cap], { encoding: 'utf8' }).stdout;
  const m = /^# compare: play calls (\d+) calls (\d+) exact (\d+) writes-differ (\d+) offsets-differ (\d+) call-count-differs (\d+)$/m.exec(out);
  assert.ok(m, out);
  const [playCalls, calls, exact, writes, offsets, shape] = m.slice(1).map(Number);
  return { playCalls, calls, exact, writes, offsets, shape, out };
}

test('a capture compares play call by play call, and a changed value, order or offset is reported', { skip }, () => {
  harness();
  const sid = makePsid();
  for (const song of ['0', '1']) {
    const cap = path.join(dir, `c${song}.cap`);
    const wrote = spawnSync(harness(), [sid, '-a', song, '-n', '100', '--blank', '--write-cap', cap], { encoding: 'utf8' });
    assert.equal(wrote.status, 0, wrote.stderr);
    const bytes = fs.readFileSync(cap);
    assert.equal(bytes.toString('latin1', 0, 7), 'SIDCAP1');
    assert.equal(bytes[11], Number(song));
    assert.equal(bytes[10], 0, 'PAL, screen off');
    const records = (bytes.length - 32) / 8;
    assert.equal(bytes.readUInt32LE(12), records);
    const rec = (i) => ({ cycle: bytes.readUInt32LE(32 + i * 8), addr: bytes.readUInt16LE(36 + i * 8), value: bytes[38 + i * 8] });
    assert.ok([...Array(records).keys()].some((i) => rec(i).addr === 0xDFFF), 'the play markers are in the log');

    const clean = compare(sid, cap);
    assert.ok(clean.playCalls >= 90, clean.out);
    assert.equal(clean.exact, clean.calls, clean.out);
    assert.deepEqual([clean.writes, clean.offsets, clean.shape], [0, 0, 0], clean.out);
    assert.match(clean.out, /largest difference 0 cycles/);

    // The fifth play call's $D400/$D401 pair, 8 cycles apart.
    const pairs = [...Array(records - 1).keys()].filter((i) => rec(i).addr === 0xD400 && rec(i + 1).addr === 0xD401);
    const at = pairs[5];
    const edit = (name, change) => {
      const copy = Buffer.from(bytes);
      change(copy);
      const file = path.join(dir, `c${song}-${name}.cap`);
      fs.writeFileSync(file, copy);
      return compare(sid, file);
    };
    const value = edit('value', (b) => { b[38 + (at + 1) * 8] ^= 0x40; });
    assert.deepEqual([value.writes, value.offsets, value.shape], [1, 0, 0], value.out);
    const order = edit('order', (b) => {
      b.writeUInt16LE(0xD401, 36 + at * 8); b.writeUInt16LE(0xD400, 36 + (at + 1) * 8);
      const v = b[38 + at * 8]; b[38 + at * 8] = b[38 + (at + 1) * 8]; b[38 + (at + 1) * 8] = v;
    });
    assert.deepEqual([order.writes, order.offsets, order.shape], [1, 0, 0], order.out);
    const offset = edit('offset', (b) => { b.writeUInt32LE(rec(at + 1).cycle + 1, 32 + (at + 1) * 8); });
    assert.deepEqual([offset.writes, offset.offsets, offset.shape], [0, 1, 0], offset.out);
    assert.match(offset.out, /^# offsets differ by: 1 1, /m);
    assert.match(offset.out, /^! play call \d+, call 0: offsets differ$/m);
    // $D401 100 cycles late: past the 64-cycle gap, so the captured play call has two calls.
    const split = edit('split', (b) => { b.writeUInt32LE(rec(at + 1).cycle + 100, 32 + (at + 1) * 8); });
    assert.deepEqual([split.writes, split.offsets, split.shape], [0, 0, 1], split.out);
    assert.match(split.out, /^! play call \d+: 2 calls captured, 1 emulated$/m);
  }
});

test('a capture with no play markers compares write by write, and a changed value, offset, start or address is reported', { skip }, () => {
  harness();
  // An RSID whose CIA 1 interrupt writes CIA 2's free-running timer and a count: three writes a call.
  const sid = ciaFixture(
    [0xA9, 0xFF, 0x8D, 0x04, 0xDD, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD,
      0xA9, 0x00, 0x8D, 0x04, 0xDC, 0xA9, 0x20, 0x8D, 0x05, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0x58],
    (spin, top) => [0x4C, top & 0xFF, top >> 8],
    { irq: [0x48, 0xAD, 0x04, 0xDD, 0x8D, 0x0D, 0xD4, 0xAD, 0x05, 0xDD, 0x8D, 0x0E, 0xD4,
      0xE6, 0xFC, 0xA5, 0xFC, 0x8D, 0x0F, 0xD4, 0xAD, 0x0D, 0xDC, 0x68, 0x40] });
  const cap = path.join(dir, 'unmarked.cap');
  const wrote = spawnSync(harness(), [sid, '-n', '100', '--blank', '--write-cap', cap], { encoding: 'utf8' });
  assert.equal(wrote.status, 0, wrote.stderr);
  const bytes = fs.readFileSync(cap);
  const records = (bytes.length - 32) / 8;
  const rec = (i) => ({ cycle: bytes.readUInt32LE(32 + i * 8), addr: bytes.readUInt16LE(36 + i * 8), value: bytes[38 + i * 8] });
  assert.ok(![...Array(records).keys()].some((i) => rec(i).addr === 0xDFFF), 'no play markers');

  // The emulation runs two frames past the capture's end, so the logs differ in length.
  const clean = compare(sid, cap);
  assert.match(clean.out, /^# no play markers in the capture/m);
  assert.ok(clean.calls >= 200, clean.out);
  assert.equal(clean.exact, clean.calls, clean.out);
  assert.deepEqual([clean.playCalls, clean.writes, clean.offsets, clean.shape], [0, 0, 0, 0], clean.out);
  assert.match(clean.out, /^# call starts moved from the first call's: 0, /m);

  // The tenth call's three writes, 8 and 12 cycles apart.
  const at = [...Array(records - 2).keys()].filter((i) => rec(i).addr === 0xD40D && rec(i + 1).addr === 0xD40E)[10];
  const edit = (name, change) => {
    const copy = Buffer.from(bytes);
    change(copy);
    const file = path.join(dir, `unmarked-${name}.cap`);
    fs.writeFileSync(file, copy);
    return compare(sid, file);
  };
  const value = edit('value', (b) => { b[38 + (at + 2) * 8] ^= 0x40; });
  assert.deepEqual([value.calls, value.writes, value.offsets], [clean.calls, 1, 0], value.out);
  const offset = edit('offset', (b) => { b.writeUInt32LE(rec(at + 1).cycle + 1, 32 + (at + 1) * 8); });
  assert.deepEqual([offset.calls, offset.writes, offset.offsets], [clean.calls, 0, 1], offset.out);
  assert.match(offset.out, /^# offsets differ by: 1 1, /m);
  assert.match(offset.out, /^! call \d+: offsets differ$/m);
  // Every write from the tenth call on 5 cycles later: each of those calls starts later, none changes.
  const start = edit('start', (b) => { for (let i = at; i < records; i++) b.writeUInt32LE(rec(i).cycle + 5, 32 + i * 8); });
  assert.equal(start.exact, clean.calls, start.out);
  const moved = /^# call starts moved from the first call's: (\d+), by up to 5 cycles; by 1 0, 2-3 0, 4-7 (\d+), /m.exec(start.out);
  assert.ok(moved && moved[1] === moved[2] && Number(moved[1]) > clean.calls - 20 && Number(moved[1]) < clean.calls, start.out);
  // Another address ends the pairing there: the calls after it are not compared.
  const address = edit('address', (b) => { b.writeUInt16LE(0xD410, 36 + (at + 1) * 8); });
  assert.match(address.out, new RegExp(`^! write ${at + 1}: captured D410=[0-9A-F]{2}, emulated D40E=`, 'm'));
  assert.ok(address.calls < 20 && address.exact === address.calls, address.out);
});

// --trace: every SID write as [cycle, address, value].
function traceOf(file, args) {
  const ran = spawnSync(harness(), [file, '--trace', ...args], { encoding: 'utf8' });
  return { status: ran.status, stderr: ran.stderr, writes: ran.stdout.split(/\r?\n/).filter((l) => l && !l.startsWith('#')).map((l) => l.split(' ').map((h, i) => parseInt(h, i ? 16 : 10))) };
}

// A stand-in for the C64's KERNAL and BASIC, so no Commodore ROM is in the repo: the jump table
// entries and the BASIC cold start the host checks, and routines that leave a mark of their own.
// IOINIT starts CIA 1's timer A at $4025 with its interrupt, RESTOR points $0314 at $EA31, CINT
// clears $0400-$04FF and sets the text color to $0E, BASIC's $E3BF sets $2B to 1. Everything else
// is RTS. With jiffyColdStart, BASIC's cold start first calls a routine at $E4B7 that calls $E453
// and sets $B0 to $72, as JiffyDOS's does. For a BASIC tune: SETMSG stores A with bit 6 set in
// $9D, CLR copies VARTAB to ARYTAB, and NEWSTT stores what the driver left into $D400-$D40A (the
// song, TXTTAB, ARYTAB, the first two links, $9D, the interrupt flag), then counts interrupts
// into $D409 from its own handler and waits, as a program that ends waits in READY.
function makeRoms({ name = 'roms', breakJumpTable = false, hangInCint = false, jiffyColdStart = false } = {}) {
  const romDir = path.join(dir, name);
  fs.mkdirSync(romDir, { recursive: true });
  const kernal = Buffer.alloc(0x2000, 0x60), basic = Buffer.alloc(0x2000, 0x60);
  const put = (addr, bytes) => Buffer.from(bytes).copy(kernal, addr - 0xE000);
  put(0xE394, [0x20, 0x53, 0xE4, 0x20, 0xBF, 0xE3]);
  put(0xE3BF, [0xA9, 0x01, 0x85, 0x2B, 0x60]);
  put(0xEA31, [0xAD, 0x0D, 0xDC, 0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40]);   // LDA $DC0D, pull A/X/Y, RTI
  put(0xFD15, [0xA9, 0x31, 0x8D, 0x14, 0x03, 0xA9, 0xEA, 0x8D, 0x15, 0x03, 0x60]);
  put(0xFDA3, [0xA9, 0x37, 0x85, 0x01, 0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x7F, 0x8D, 0x0D, 0xDC,
    0xA9, 0x25, 0x8D, 0x04, 0xDC, 0xA9, 0x40, 0x8D, 0x05, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0x60]);
  put(0xFE47, [0x40]);
  put(0xFF48, [0x48, 0x8A, 0x48, 0x98, 0x48, 0x6C, 0x14, 0x03]);           // push A/X/Y, JMP ($0314)
  put(0xFF5B, [0xA2, 0x00, 0xA9, 0x20, 0x9D, 0x00, 0x04, 0xE8, 0xD0, 0xFA, 0xA9, 0x0E, 0x8D, 0x86, 0x02, 0x60]);
  put(0xFF81, [0x4C, 0x5B, 0xFF, 0x4C, 0xA3, 0xFD, 0x60, 0x60, 0x60, 0x4C, 0x15, 0xFD]);
  if (breakJumpTable) put(0xFF84, [0x60]);
  if (hangInCint) put(0xFF5B, [0x4C, 0x5B, 0xFF]);
  if (jiffyColdStart) {
    put(0xE394, [0x20, 0xB7, 0xE4]);
    put(0xE4B7, [0x20, 0x53, 0xE4, 0xA9, 0x72, 0x85, 0xB0, 0x60]);
  }
  put(0xFFFA, [0x47, 0xFE, 0xE2, 0xFC, 0x48, 0xFF]);
  put(0xFF90, [0x09, 0x40, 0x85, 0x9D, 0x60]);
  basic[0] = 0x94; basic[1] = 0xE3;
  const basicPut = (addr, bytes) => Buffer.from(bytes).copy(basic, addr - 0xA000);
  basicPut(0xA659, [0xA5, 0x2D, 0x85, 0x2F, 0xA5, 0x2E, 0x85, 0x30, 0x60]);
  const store = (from, reg) => [...(from < 0x100 ? [0xA5, from] : [0xAD, from & 0xFF, from >> 8]), 0x8D, reg, 0xD4];
  const handler = 0xA900, wait = 0xA7AE + 68;   // the JMP to itself after the stores
  basicPut(0xA7AE, [...store(0x030C, 0x00), ...store(0x2B, 0x01), ...store(0x2C, 0x02), ...store(0x2F, 0x03), ...store(0x30, 0x04),
    ...store(0x0801, 0x05), ...store(0x0802, 0x06), ...store(0x9D, 0x07), ...store(0x0808, 0x0A),
    0x08, 0x68, 0x29, 0x04, 0x8D, 0x08, 0xD4,
    0x78, 0xA9, handler & 0xFF, 0x8D, 0x14, 0x03, 0xA9, handler >> 8, 0x8D, 0x15, 0x03, 0x58, 0x4C, wait & 0xFF, wait >> 8]);
  basicPut(handler, [0xE6, 0x02, 0xA5, 0x02, 0x8D, 0x09, 0xD4, 0x4C, 0x31, 0xEA]);
  fs.writeFileSync(path.join(romDir, 'kernal'), kernal);
  fs.writeFileSync(path.join(romDir, 'basic'), basic);
  return romDir;
}

test('an RSID runs on the C64 ROMs given, booted before the tune is written, and a ROM that fails the check is refused', { skip }, () => {
  harness();
  const roms = makeRoms();
  // Init sets its own handler in $0314 and stores what the boot left: CINT's text color, RAMTAS's
  // top of memory, BASIC's $2B and $B0. The handler counts into $D400 and leaves through $EA31.
  const handler = 0x1055;
  const rsid = makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x4C, 0x32, 0x10], moreCode: [
    0x78, 0xA9, handler & 0xFF, 0x8D, 0x14, 0x03, 0xA9, handler >> 8, 0x8D, 0x15, 0x03,
    0xAD, 0x86, 0x02, 0x8D, 0x01, 0xD4, 0xAD, 0x84, 0x02, 0x8D, 0x02, 0xD4, 0xA5, 0x2B, 0x8D, 0x03, 0xD4, 0xA5, 0xB0, 0x8D, 0x04, 0xD4, 0x58, 0x60,
    0xEE, 0x31, 0x10, 0xAD, 0x31, 0x10, 0x8D, 0x00, 0xD4, 0x4C, 0x31, 0xEA,
  ] });
  const got = traceOf(rsid, ['-n', '20', '--roms', roms, '--no-volume-preset']);
  assert.equal(got.status, 0, got.stderr);
  const booted = [[0xD401, 0x0E], [0xD402, 0xA0], [0xD403, 0x01]];
  assert.deepEqual(got.writes.slice(0, 4).map((w) => w.slice(1)), [...booted, [0xD404, 0x00]]);
  const counts = got.writes.filter((w) => w[1] === 0xD400);
  assert.ok(counts.length >= 20, `${counts.length} interrupts`);
  assert.deepEqual(counts.map((w) => w[2]), counts.map((_, i) => i + 1));
  // IOINIT's timer period; each interrupt lands somewhere in the idle JMP's three cycles.
  const span = counts.at(-1)[0] - counts[0][0];
  assert.ok(Math.abs(span - (counts.length - 1) * 0x4026) <= 2, `${span} cycles for ${counts.length - 1} periods`);
  assert.deepEqual(traceOf(rsid, ['-n', '20', '--roms', roms, '--no-fast-idle', '--no-volume-preset']).writes, got.writes);

  // A KERNAL whose BASIC cold start calls a routine of its own first boots through it.
  const jiffy = traceOf(rsid, ['-n', '20', '--roms', makeRoms({ name: 'jiffy', jiffyColdStart: true }), '--no-volume-preset']);
  assert.equal(jiffy.status, 0, jiffy.stderr);
  assert.deepEqual(jiffy.writes.slice(0, 4).map((w) => w.slice(1)), [...booted, [0xD404, 0x72]]);

  const bad = traceOf(rsid, ['-n', '1', '--roms', makeRoms({ name: 'bad', breakJumpTable: true })]);
  assert.equal(bad.status, 1);
  assert.match(bad.stderr, /not a C64's KERNAL and BASIC/);

  // A boot that never reaches its wait leaves the tune on the pseudo-KERNAL, which still plays it.
  const hung = spawnSync(harness(), [rsid, '--trace', '-n', '20', '--roms', makeRoms({ name: 'hung', hangInCint: true })], { encoding: 'utf8' });
  assert.equal(hung.status, 0, hung.stderr);
  assert.match(hung.stdout, /^# the ROMs' boot timed out/m);
  assert.ok(hung.stdout.split(/\r?\n/).filter((l) => / D400 /.test(l)).length >= 10, hung.stdout.slice(0, 400));

  // A PSID keeps the pseudo-KERNAL.
  const psid = makePsid();
  assert.deepEqual(traceOf(psid, ['-n', '50', '--roms', roms]).writes, traceOf(psid, ['-n', '50']).writes);
});

test("a tune that runs its own code over the driver's page is not taken for the driver's idle", { skip }, () => {
  harness();
  // Init fills the driver's page with NOPs and puts a loop at its end that counts into $D400 and
  // jumps back to the page's start, so the CPU runs through the idle loop's address every lap.
  const page = Number.parseInt(/ driver \$([0-9A-F]{2})00 /.exec(spawnSync(harness(),
    [makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1 }), '-n', '1'], { encoding: 'utf8' }).stdout)[1], 16);
  const rsid = makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x4C, 0x32, 0x10], moreCode: [
    0x78, 0xA2, 0x00, 0xA9, 0xEA, 0x9D, 0x00, page, 0xE8, 0xD0, 0xF8,
    0xA2, 0x0B, 0xBD, 0x4B, 0x10, 0x9D, 0xF0, page, 0xCA, 0x10, 0xF7, 0x4C, 0x00, page,
    0xEE, 0x00, 0x20, 0xAD, 0x00, 0x20, 0x8D, 0x00, 0xD4, 0x4C, 0x00, page,
  ] });
  for (const args of [[], ['--roms', makeRoms()]]) {
    const got = traceOf(rsid, ['-n', '20', ...args]);
    assert.equal(got.status, 0, got.stderr);
    assert.ok(got.writes.length > 500, `${args[0] ?? 'pseudo-KERNAL'}: ${got.writes.length} writes`);
    assert.deepEqual(got.writes, traceOf(rsid, ['-n', '20', ...args, '--no-fast-idle']).writes, args[0] ?? 'pseudo-KERNAL');
  }
});

test("an RSID's init runs with interrupts on, on the C64 ROMs and without them; a PSID's with them off", { skip }, () => {
  harness();
  // Init stores the interrupt flag it was entered with into $D405, sets its handler in $0314 with
  // the flag kept, and waits in JMP * for the handler, which counts into $D400.
  const handler = 0x1049;
  const rsid = makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x4C, 0x32, 0x10], moreCode: [
    0x08, 0x68, 0x48, 0x29, 0x04, 0x8D, 0x05, 0xD4,
    0x78, 0xA9, handler & 0xFF, 0x8D, 0x14, 0x03, 0xA9, handler >> 8, 0x8D, 0x15, 0x03, 0x28, 0x4C, 0x46, 0x10,
    0xEE, 0x31, 0x10, 0xAD, 0x31, 0x10, 0x8D, 0x00, 0xD4, 0x4C, 0x31, 0xEA,
  ] });
  for (const args of [['--roms', makeRoms()], []]) {
    const got = traceOf(rsid, ['-n', '20', ...args, '--no-volume-preset']);
    assert.equal(got.status, 0, got.stderr);
    assert.deepEqual(got.writes[0].slice(1), [0xD405, 0x00], `${args[0] ?? 'pseudo-KERNAL'}: I clear in init`);
    const counts = got.writes.filter((w) => w[1] === 0xD400).length;
    assert.ok(counts >= 20, `${args[0] ?? 'pseudo-KERNAL'}: ${counts} interrupts`);
    assert.deepEqual(traceOf(rsid, ['-n', '20', ...args, '--no-fast-idle', '--no-volume-preset']).writes, got.writes);
  }
  const psid = makePsid({ initCode: [0x08, 0x68, 0x29, 0x04, 0x8D, 0x05, 0xD4, 0x60] });
  assert.deepEqual(traceOf(psid, ['-n', '2', '--no-volume-preset']).writes[0].slice(1), [0xD405, 0x04]);
});

// A C64 BASIC tune: 10 PRINT 1, 20 END, both lines linked to $1234, which the load fixes.
function makeBasicSid({ songs = 3 } = {}) {
  const header = Buffer.alloc(0x7C);
  header.write('RSID', 0, 'latin1');
  header.writeUInt16BE(2, 4);
  header.writeUInt16BE(0x7C, 6);
  header.writeUInt16BE(songs, 0x0E);
  header.writeUInt16BE(1, 0x10);
  header.writeUInt16BE(0x0006, 0x76);   // C64 BASIC, PAL
  const program = [0x34, 0x12, 10, 0, 0x99, 0x31, 0x00, 0x34, 0x12, 20, 0, 0x80, 0x00, 0x00, 0x00];
  const file = path.join(dir, `b${Math.random().toString(36).slice(2)}.sid`);
  fs.writeFileSync(file, Buffer.concat([header, Buffer.from([0x01, 0x08, ...program])]));
  return file;
}

test('a BASIC tune is loaded and RUN on the C64 ROMs given, and cannot run without them', { skip }, () => {
  harness();
  const roms = makeRoms({ name: 'basicRoms' });
  const tune = makeBasicSid();
  const got = traceOf(tune, ['-n', '20', '-a', '2', '--roms', roms, '--no-volume-preset']);
  assert.equal(got.status, 0, got.stderr);
  // The song in $030C, TXTTAB at the program, VARTAB past its end (ARYTAB after CLR), the lines
  // relinked, SETMSG called with 0, interrupts on.
  assert.deepEqual(got.writes.slice(0, 10).map((w) => w.slice(1)), [[0xD400, 2], [0xD401, 0x01], [0xD402, 0x08], [0xD403, 0x10],
    [0xD404, 0x08], [0xD405, 0x08], [0xD406, 0x08], [0xD407, 0x40], [0xD40A, 0x0E], [0xD408, 0x00]]);
  const counts = got.writes.filter((w) => w[1] === 0xD409);
  assert.ok(counts.length >= 20, `${counts.length} interrupts`);
  assert.deepEqual(counts.map((w) => w[2]), counts.map((_, i) => i + 1));
  assert.deepEqual(traceOf(tune, ['-n', '20', '-a', '2', '--roms', roms, '--no-fast-idle', '--no-volume-preset']).writes, got.writes);

  const noRoms = spawnSync(harness(), [tune, '--trace', '-n', '5'], { encoding: 'utf8' });
  assert.equal(noRoms.status, 3);
  assert.match(noRoms.stdout, /^# unsupported: C64 BASIC tune without --roms/m);

  // A boot that never reaches its wait leaves no BASIC to run the tune: it stays silent.
  const hung = spawnSync(harness(), [tune, '--trace', '-n', '20', '--roms', makeRoms({ name: 'basicHung', hangInCint: true }), '--no-volume-preset'], { encoding: 'utf8' });
  assert.equal(hung.status, 0, hung.stderr);
  assert.match(hung.stdout, /^# the ROMs' boot timed out: a BASIC tune cannot run/m);
  assert.equal(hung.stdout.split(/\r?\n/).filter((l) => l && !l.startsWith('#')).length, 0, hung.stdout.slice(0, 400));
});

test("CIA 2's serial data register reads back, its port A reads the serial lines the C64 drives, and a timer counts from $FFFF", { skip }, () => {
  harness();
  // DDR $3F, then $DD00 = $07 (lines released), $17 (clock pulled low), $27 (data pulled low),
  // each read back into $D404-$D406; $40 into $DD0C, read back into $D407. Then timer A starts
  // with no load and is polled until it underflows, into $D408.
  const read = (v, reg) => [0xA9, v, 0x8D, 0x00, 0xDD, 0xAD, 0x00, 0xDD, 0x8D, reg, 0xD4];
  const file = makePsid({ initCode: [0x4C, 0x32, 0x10], moreCode: [
    0xA9, 0x3F, 0x8D, 0x02, 0xDD, ...read(0x07, 0x04), ...read(0x17, 0x05), ...read(0x27, 0x06),
    0xA9, 0x40, 0x8D, 0x0C, 0xDD, 0xAD, 0x0C, 0xDD, 0x8D, 0x07, 0xD4,
    0xA9, 0x01, 0x8D, 0x0E, 0xDD, 0xAD, 0x0D, 0xDD, 0x29, 0x01, 0xF0, 0xF9, 0x8D, 0x08, 0xD4, 0x60,
  ] });
  const got = traceOf(file, ['-n', '5']);
  assert.equal(got.status, 0, got.stderr);
  const mine = got.writes.filter((w) => w[1] >= 0xD404 && w[1] <= 0xD408);
  assert.deepEqual(mine.map((w) => w.slice(1)), [[0xD404, 0xC7], [0xD405, 0x97], [0xD406, 0x67], [0xD407, 0x40], [0xD408, 0x01]]);
  const counted = mine[4][0] - mine[3][0];
  assert.ok(counted > 0x10000 && counted < 0x10000 + 40, `${counted} cycles to the first underflow`);
});

// RSIDs for the lazy CIA tick: no KERNAL ($01 = $35), the tune's own vectors at $FFFE and $FFFA,
// both CIAs' interrupts off until the setup turns them on. 'spin' runs A times round a loop that
// writes memory, about 8 cycles each, so no skip covers it and the CPU stays busy.
function ciaFixture(setup, main, { irq = [0x40], nmi = [0x40] } = {}) {
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const blocks = [
    (at) => [0x78, 0xA9, 0x35, 0x85, 0x01, 0xA9, lo(at[2]), 0x8D, 0xFE, 0xFF, 0xA9, hi(at[2]), 0x8D, 0xFF, 0xFF,
      0xA9, lo(at[3]), 0x8D, 0xFA, 0xFF, 0xA9, hi(at[3]), 0x8D, 0xFB, 0xFF,
      0xA9, 0x7F, 0x8D, 0x0D, 0xDC, 0x8D, 0x0D, 0xDD, 0xAD, 0x0D, 0xDC, 0xAD, 0x0D, 0xDD, ...setup, 0x4C, lo(at[4]), hi(at[4])],
    () => [0x85, 0xFB, 0xC6, 0xFB, 0xD0, 0xFC, 0x60],
    () => irq,
    () => nmi,
    (at) => main((n) => [0xA9, n, 0x20, lo(at[1]), hi(at[1])], at[4]),
  ];
  const at = [];
  blocks.reduce((a, b) => { at.push(a); return a + b([]).length; }, 0x1032);
  return makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x4C, 0x32, 0x10],
    moreCode: blocks.flatMap((b) => b(at)) });
}

test("a badline holds the CPU from its first read in cycles 12-54, the skips count it, and the screen-off bit at line $30 decides", { skip }, () => {
  harness();
  // A loop of 15 cycles that stores a count into $D400, so no skip covers it; nothing interrupts it.
  const store = (d011) => ciaFixture(d011 === undefined ? [] : [0xA9, d011, 0x8D, 0x11, 0xD0],
    (spin, top) => [0xE6, 0xFB, 0xA5, 0xFB, 0x8D, 0x00, 0xD4, 0x4C, top & 0xFF, top >> 8]);
  const gaps = (file, args = []) => {
    const t = traceOf(file, ['-n', '4', ...args]);
    assert.equal(t.status, 0, t.stderr);
    const w = t.writes.filter((x) => x[1] === 0xD400);
    return w.slice(1).map((x, i) => ({ from: w[i][0], to: x[0], gap: x[0] - w[i][0] }));
  };
  // An RSID starts with $D011 = $9B: the screen on, YSCROLL 3.
  for (const [d011, ys] of [[undefined, 3], [0x98, 0]]) {
    const file = store(d011);
    const g = gaps(file);
    const long = g.filter((x) => x.gap !== 15);
    // The stall is 43 cycles less the writes the loop still makes in cycles 12-14: INC's two, STA's one.
    assert.ok(long.every((x) => x.gap >= 15 + 41 && x.gap <= 15 + 43), `$D011 ${d011}: ${[...new Set(long.map((x) => x.gap))]}`);
    assert.ok(new Set(long.map((x) => x.gap)).size > 1, `$D011 ${d011}: every stall the same length`);
    // 25 badlines a frame, lines $30-$F7 whose low bits are YSCROLL, each in one gap.
    assert.ok(Math.abs(long.length - 4 * 25) <= 1, `$D011 ${d011}: ${long.length} long gaps in 4 frames`);
    const lineOf = (c) => Math.floor(c / 63) % 312;
    assert.ok(long.every((x) => [lineOf(x.from), lineOf(x.to)].some((l) => l >= 0x30 && l < 0xF8 && (l & 7) === ys)), `$D011 ${d011}: a stall off a badline`);
    assert.deepEqual(gaps(file, ['--no-badlines']).filter((x) => x.gap !== 15), [], `$D011 ${d011}, no badlines`);
    for (const args of [['--no-fast-idle'], ['--no-lazy-cia']]) assert.deepEqual(gaps(file, args), g, `$D011 ${d011} ${args}`);
  }
  // The screen off before line $30: no badlines in any frame.
  assert.deepEqual(gaps(store(0x8B)).filter((x) => x.gap !== 15), []);
});

test("a read held in a badline's cycles 12-14 leaves the CIA's flags for the read that completes", { skip }, () => {
  harness();
  // CIA 1's interrupt every 301-307 cycles, acknowledged with INC $DC0D as digi players acknowledge
  // theirs, the screen on. Whether its read meets cycle 12 of a badline hangs on the period; with
  // these it does within a few frames. Were the flags cleared there, the INC would read 0 and write
  // back $01, which turns the timer's interrupt off, and the count in $D400 would stop.
  for (let period = 301; period <= 307; period++) {
    const latch = period - 1;
    const file = ciaFixture([0xA9, 0x1B, 0x8D, 0x11, 0xD0, 0xA9, latch & 0xFF, 0x8D, 0x04, 0xDC, 0xA9, latch >> 8, 0x8D, 0x05, 0xDC,
      0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0x58],
    (spin, top) => [0x4C, top & 0xFF, top >> 8],
    { irq: [0x48, 0xEE, 0x0D, 0xDC, 0xE6, 0xFC, 0xA5, 0xFC, 0x8D, 0x00, 0xD4, 0x68, 0x40] });
    const t = idleTrace(file, []);
    const counts = t.writes.filter((l) => / D400 /.test(l)).length;
    assert.ok(counts >= 50 * 19656 / period - 4, `period ${period}: ${counts} interrupts in 50 frames`);
    assert.deepEqual(idleTrace(file, ['--no-fast-idle', '--no-lazy-cia']).writes, t.writes, `period ${period}: no skip, every cycle ticked`);
  }
});

test('a badline stall is skipped, and the loop skip loses little to each badline', { skip }, () => {
  harness();
  const badlines = 50 * 25;   // idleTrace's 50 frames
  // The store loop no other skip covers: what is skipped is the stalls, cycles 15-54 of each badline.
  const store = ciaFixture([], (spin, top) => [0xE6, 0xFB, 0xA5, 0xFB, 0x8D, 0x00, 0xD4, 0x4C, top & 0xFF, top >> 8]);
  const held = idleTrace(store, []);
  assert.ok(held.skipped >= badlines * 35, `${held.skipped} cycles of stalls skipped`);
  assert.equal(idleTrace(store, ['--no-badlines']).skipped, 0);
  assert.deepEqual(idleTrace(store, ['--no-fast-idle']).writes, held.writes);
  // A steady 8-cycle loop that stores to RAM: the iteration a badline stalls counts as one like the
  // others, so the skip goes on after it; ticked are that iteration and the held cycles whose read
  // reaches the bus.
  const steady = ciaFixture([], (spin, top) => [0xA9, 0x00, 0x85, 0xFC, 0xF0, 0xFA]);
  const lost = idleTrace(steady, ['--no-badlines']).skipped - idleTrace(steady, []).skipped;
  assert.ok(lost <= badlines * 19, `${lost} more cycles ticked with badlines`);
});

test("sprite fetches hold the CPU in their cycles, on the lines the VIC's DMA rules give, and the skips keep every write in place", { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const range = (a, b) => Array.from({ length: b - a }, (_, i) => a + i);
  // The badline test's store loop: 15 cycles, nothing else running. The screen is off unless d011
  // says otherwise; sprites are fetched either way.
  const loop = (top) => [0xE6, 0xFB, 0xA5, 0xFB, 0x8D, 0x00, 0xD4, 0x4C, lo(top), hi(top)];
  // Or a chain of STA $D400, a write every 4 cycles: a held CPU resumes with the read it was held on,
  // so its first write after a stall comes 2 to 4 cycles after the last BA-low cycle, and 2 where
  // the stall caught the STA's last read.
  const chain = (top) => [...Array(40).fill([0x8D, 0x00, 0xD4]).flat(), 0x4C, lo(top), hi(top)];
  const fixture = ({ sprites, y, d011 = 0x0B, d017 = 0, write = null, body = loop }) => ciaFixture([
    0xA9, d011, 0x8D, 0x11, 0xD0, ...sprites.flatMap((n) => [0xA9, y, 0x8D, 1 + 2 * n, 0xD0]),
    0xA9, d017, 0x8D, 0x17, 0xD0, 0xA9, sprites.reduce((m, n) => m | (1 << n), 0), 0x8D, 0x15, 0xD0],
  // With write: wait for that line, then about 21 cycles (well past cycle 15, well before 55), store
  // the value in the VIC register, then the loop.
  (spin, top) => write === null ? body(top) : [0xAD, 0x12, 0xD0, 0xC9, write.line, 0xD0, 0xF9, 0xA2, 0x04, 0xCA, 0xD0, 0xFD,
    0xA9, write.value, 0x8D, write.reg, 0xD0, ...loop(top + 17)]);
  const gaps = (file, args) => {
    const t = traceOf(file, ['-n', '4', ...args]);
    assert.equal(t.status, 0, t.stderr);
    const w = t.writes.filter((x) => x[1] === 0xD400);
    return w.slice(1).map((x, i) => ({ from: w[i][0], to: x[0], gap: x[0] - w[i][0] }));
  };
  // The cycles BA is low in, and those of them the VIC holds the bus in, as offsets from a frame's
  // start (cycle n is offset n - 1 from its line's start): sprite n's five from cycle cpl - 8 + 2n of
  // each line it fetches on, the last two its fetches; a badline's from 12 to 54, from 15 the VIC's.
  const expect = ({ sprites, groups, ntsc, badlines }) => {
    const cpl = ntsc ? 65 : 63, ba = new Set(), held = new Set();
    for (const g of groups) for (const n of sprites) for (let r = 0; r < 5; r++) {
      const c = g * cpl + cpl - 9 + 2 * n + r;
      ba.add(c);
      if (r >= 3) held.add(c);
    }
    for (const l of badlines ?? []) for (let c = 11; c < 54; c++) { ba.add(l * cpl + c); if (c >= 14) held.add(l * cpl + c); }
    return { ba, held };
  };
  const checkFrames = (name, g, frames, { ba, held }, ntsc) => {
    const frame = ntsc ? 65 * 263 : 63 * 312;
    for (const f of frames) {
      const start = f * frame, long = g.filter((x) => x.from >= start && x.from < start + frame && x.gap !== 15);
      // Every stall is in BA-low cycles, every cycle the VIC holds the bus in is in a stall, and the
      // CPU loses at least those and at most the BA-low ones (it may still write in the rest).
      for (const x of long) assert.ok(range(x.from + 1, x.to).some((c) => ba.has(c - start)), `${name}: frame ${f}: a stall at ${x.from - start} off the VIC's cycles`);
      // No write lands in a cycle the VIC holds the bus in.
      const inFrame = g.filter((x) => x.to >= start && x.to < start + frame).map((x) => x.to - start);
      for (const c of inFrame) assert.ok(!held.has(c), `${name}: frame ${f}: a write at ${c}, a cycle the VIC holds`);
      for (const c of held) assert.ok(long.some((x) => x.from < start + c && start + c < x.to), `${name}: frame ${f}: offset ${c} not held`);
      const lost = long.reduce((a, x) => a + x.gap - 15, 0);
      assert.ok(lost >= held.size && lost <= ba.size, `${name}: frame ${f}: ${lost} cycles lost, ${held.size}-${ba.size} expected`);
    }
  };
  const ys3 = range(0x30, 0xF8).filter((l) => (l & 7) === 3);
  const cases = [
    { name: 'sprite 0', sprites: [0], y: 100, groups: range(100, 121) },
    { name: 'sprite 7, fetched on the next line', sprites: [7], y: 100, groups: range(100, 121) },
    { name: 'all eight', sprites: [0, 1, 2, 3, 4, 5, 6, 7], y: 100, groups: range(100, 121) },
    { name: 'sprites 0 and 2', sprites: [0, 2], y: 100, groups: range(100, 121) },
    { name: 'sprites 0 and 3', sprites: [0, 3], y: 100, groups: range(100, 121) },
    { name: 'sprite 1 Y-expanded', sprites: [1], y: 100, d017: 0x02, groups: range(100, 142) },
    { name: 'sprite 0 at Y 20, met twice a PAL frame', sprites: [0], y: 20, groups: [...range(20, 41), ...range(276, 297)] },
    { name: 'NTSC, all eight', sprites: [0, 1, 2, 3, 4, 5, 6, 7], y: 100, groups: range(100, 121), ntsc: true },
    { name: 'NTSC, sprites 2 and 3 across the line end', sprites: [2, 3], y: 100, groups: range(100, 121), ntsc: true },
    { name: 'sprite 0 on badlines', sprites: [0], y: 0x3A, groups: range(0x3A, 0x4F), d011: 0x1B, badlines: ys3 },
  ];
  const stallEnds = (name, g, { ba }, ntsc) => {
    const frame = ntsc ? 65 * 263 : 63 * 312, ends = new Set();
    for (const x of g.filter((x) => x.gap > 7 && x.from >= frame)) {
      let b = x.to - 1;
      while (b > x.from && !ba.has(b % frame)) b--;
      assert.ok(b > x.from, `${name}: a gap at ${x.from % frame} with no BA-low cycle`);
      ends.add(x.to - b);
    }
    assert.ok([...ends].every((d) => d >= 2 && d <= 7), `${name}: writes ${[...ends]} cycles after BA rose`);
    assert.ok(ends.has(2), `${name}: no write 2 cycles after BA rose (${[...ends]})`);
  };
  for (const c of cases) {
    const file = fixture(c), args = c.ntsc ? ['--ntsc'] : [];
    stallEnds(c.name, gaps(fixture({ ...c, body: chain }), args), expect(c), c.ntsc);
    const g = gaps(file, args);
    checkFrames(c.name, g, [1, 2], expect(c), c.ntsc);
    checkFrames(`${c.name}, no sprite DMA`, gaps(file, [...args, '--no-sprite-dma']), [1, 2], expect({ ...c, groups: [] }), c.ntsc);
    for (const more of [['--no-fast-idle'], ['--no-lazy-cia']]) assert.deepEqual(gaps(file, [...args, ...more]), g, `${c.name} ${more}`);
  }
  // $D015 cleared in line 110 of the first frame: the fetches run on to line 120, and none follow.
  const cleared = gaps(fixture({ sprites: [0, 5], y: 100, write: { line: 110, reg: 0x15, value: 0 } }), []);
  checkFrames('$D015 cleared', cleared.filter((x) => x.from >= 111 * 63), [0], expect({ sprites: [0, 5], groups: range(111, 121) }));
  checkFrames('$D015 cleared', cleared, [1, 2], expect({ sprites: [], groups: [] }));
  // $D017 cleared in line 111 of the first frame, the second line of a Y-expanded row (flip-flop
  // clear): clearing sets it, so row 5 is fetched on lines 110-111 and rows 6-20 on lines 112-126.
  // The frames after are plain: 21 lines.
  const unexpanded = gaps(fixture({ sprites: [1], y: 100, d017: 0x02, write: { line: 111, reg: 0x17, value: 0 } }), []);
  checkFrames('$D017 cleared', unexpanded.filter((x) => x.from >= 112 * 63), [0], expect({ sprites: [1], groups: range(112, 127) }));
  checkFrames('$D017 cleared', unexpanded, [1, 2], expect({ sprites: [1], groups: range(100, 121) }));
  // Sprite 0 turning on in line 105 below sprite 2, which has fetched since line 100: a skip that starts
  // before the check stops at sprite 0's window, the earlier of the two. The main loop is steady, so the
  // loop skip covers it, and a CIA interrupt writes $D400: a skip that ran through a stall would move
  // the writes after it.
  for (let period = 997; period <= 1003; period++) {
    const latch = period - 1;
    const below = ciaFixture([0xA9, 0x0B, 0x8D, 0x11, 0xD0, 0xA9, 100, 0x8D, 0x05, 0xD0, 0xA9, 105, 0x8D, 0x01, 0xD0,
      0xA9, 0x05, 0x8D, 0x15, 0xD0, 0xA9, lo(latch), 0x8D, 0x04, 0xDC, 0xA9, hi(latch), 0x8D, 0x05, 0xDC,
      0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0x58],
    () => [0xA9, 0x00, 0x85, 0xFD, 0xF0, 0xFA],
    { irq: [0x48, 0xEE, 0x0D, 0xDC, 0xE6, 0xFC, 0xA5, 0xFC, 0x8D, 0x00, 0xD4, 0x68, 0x40] });
    const t = idleTrace(below, []);
    assert.ok(t.skipped > 0, `sprite 0 below sprite 2, period ${period}: nothing skipped`);
    assert.deepEqual(idleTrace(below, ['--no-fast-idle']).writes, t.writes, `sprite 0 below sprite 2, period ${period}: no skip`);
  }
});

test('a CIA left untouched while it only counts gives the trace of one ticked every cycle', { skip }, () => {
  harness();
  const lo = (a) => a & 0xFF, hi = (a) => a >> 8;
  const jmp = (top) => [0x4C, lo(top), hi(top)];
  const cases = {
    // Both of CIA 2's timers free-running, read at changing points of their count.
    'timers read mid-count': [ciaFixture(
      [0xA9, 0x34, 0x8D, 0x04, 0xDD, 0xA9, 0x12, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD,
        0xA9, 0x77, 0x8D, 0x06, 0xDD, 0xA9, 0x07, 0x8D, 0x07, 0xDD, 0xA9, 0x11, 0x8D, 0x0F, 0xDD],
      (spin, top) => [...spin(37), 0xAD, 0x04, 0xDD, 0x8D, 0x00, 0xD4, 0xAD, 0x05, 0xDD, 0x8D, 0x01, 0xD4,
        0xAD, 0x06, 0xDD, 0x8D, 0x02, 0xD4, ...spin(91), 0xAD, 0x07, 0xDD, 0x8D, 0x03, 0xD4, ...jmp(top)]), 0],
    // CIA 1's timer B counting timer A's underflows; its count and the ICR's flags read back.
    "timer B counting A's underflows": [ciaFixture(
      [0xA9, 0x40, 0x8D, 0x04, 0xDC, 0xA9, 0x00, 0x8D, 0x05, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC,
        0xA9, 0x09, 0x8D, 0x06, 0xDC, 0xA9, 0x00, 0x8D, 0x07, 0xDC, 0xA9, 0x51, 0x8D, 0x0F, 0xDC],
      (spin, top) => [...spin(53), 0xAD, 0x06, 0xDC, 0x8D, 0x04, 0xD4, 0xAD, 0x0D, 0xDC, 0x8D, 0x05, 0xD4, ...jmp(top)]), 0],
    // A one-shot whose interrupt handler starts it again.
    'one-shot restarted from its interrupt': [ciaFixture(
      [0xA9, 0x00, 0x8D, 0x04, 0xDC, 0xA9, 0x03, 0x8D, 0x05, 0xDC, 0xA9, 0x19, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0x58],
      (spin, top) => [...spin(77), 0xAD, 0x04, 0xDC, 0x8D, 0x08, 0xD4, ...jmp(top)],
      { irq: [0x48, 0xE6, 0xFC, 0xA5, 0xFC, 0x8D, 0x06, 0xD4, 0xAD, 0x0D, 0xDC, 0x8D, 0x07, 0xD4,
        0xA9, 0x19, 0x8D, 0x0E, 0xDC, 0x68, 0x40] }), 0],
    // An interrupt held under SEI through several underflows, acknowledged now and then.
    'held IRQ acknowledged late': [ciaFixture(
      [0xA9, 0x00, 0x8D, 0x04, 0xDC, 0xA9, 0x05, 0x8D, 0x05, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC],
      (spin, top) => [...spin(250), 0xAD, 0x0D, 0xDC, 0x8D, 0x09, 0xD4, 0xAD, 0x04, 0xDC, 0x8D, 0x0A, 0xD4, ...spin(13), ...jmp(top)]), 0],
    // CIA 2's NMI every 292 cycles, acknowledged in its handler, as a sample player's.
    'NMI acknowledged in its handler': [ciaFixture(
      [0xA9, 0x23, 0x8D, 0x04, 0xDD, 0xA9, 0x01, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD, 0xA9, 0x81, 0x8D, 0x0D, 0xDD],
      (spin, top) => [...spin(150), 0xAD, 0x04, 0xDD, 0x8D, 0x0C, 0xD4, ...jmp(top)],
      { nmi: [0x48, 0xE6, 0xFD, 0xA5, 0xFD, 0x8D, 0x0B, 0xD4, 0xAD, 0x0D, 0xDD, 0x68, 0x40] }), 0],
    // The same NMI never acknowledged: its line stays low after the one edge the CPU takes.
    'NMI held after its edge': [ciaFixture(
      [0xA9, 0x00, 0x8D, 0x04, 0xDD, 0xA9, 0x04, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD, 0xA9, 0x81, 0x8D, 0x0D, 0xDD],
      (spin, top) => [...spin(100), 0xAD, 0x04, 0xDD, 0x8D, 0x0C, 0xD4, ...jmp(top)],
      { nmi: [0x48, 0xE6, 0xFD, 0xA5, 0xFD, 0x8D, 0x0B, 0xD4, 0x68, 0x40] }), 0],
    // JMP * between CIA 1's interrupts, which the loop skip covers; the handler reads CIA 2's
    // free-running timer, which nothing addressed since the last interrupt.
    'a wait the skip covers': [ciaFixture(
      [0xA9, 0xFF, 0x8D, 0x04, 0xDD, 0x8D, 0x05, 0xDD, 0xA9, 0x11, 0x8D, 0x0E, 0xDD,
        0xA9, 0x00, 0x8D, 0x04, 0xDC, 0xA9, 0x20, 0x8D, 0x05, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC, 0xA9, 0x81, 0x8D, 0x0D, 0xDC, 0x58],
      (spin, top) => jmp(top),
      { irq: [0x48, 0xAD, 0x04, 0xDD, 0x8D, 0x0D, 0xD4, 0xAD, 0x05, 0xDD, 0x8D, 0x0E, 0xD4, 0xAD, 0x0D, 0xDC, 0x68, 0x40] }), 40],
  };
  for (const [name, [file, frames]] of Object.entries(cases)) {
    const lazy = idleTrace(file, []);
    assert.ok(lazy.writes.length > 40, `${name}: ${lazy.writes.length} writes`);
    assert.ok(lazy.skipped >= frames * 19656, `${name}: only ${lazy.skipped} cycles skipped in 50 frames`);
    // Of both CIAs' cycles the skip did not cover, these leave 92-99 % untouched.
    const ran = 2 * (50 * 19656 - lazy.skipped);
    assert.ok(lazy.untouched > 0.8 * ran, `${name}: ${lazy.untouched} of ${ran} CIA cycles left untouched`);
    const ticked = idleTrace(file, ['--no-lazy-cia']);
    assert.equal(ticked.untouched, 0, `${name}, every cycle ticked`);
    assert.deepEqual(ticked.writes, lazy.writes, `${name}, every cycle ticked`);
    assert.deepEqual(idleTrace(file, ['--no-fast-idle']).writes, lazy.writes, `${name}, no skip`);
    assert.deepEqual(idleTrace(file, ['--no-fast-idle', '--no-lazy-cia']).writes, lazy.writes, `${name}, neither`);
  }
  const held = idleTrace(cases['NMI held after its edge'][0], []).writes.filter((l) => / D40B /.test(l)).length;
  assert.equal(held, 1, `a held NMI was taken ${held} times`);
});

test('the time-of-day clock is stopped until tenths is written, and counts tenths from the mains', { skip }, () => {
  harness();
  // CRA bit 7 picks the divider, then the clock is written hours first (tenths, written last,
  // starts it). The loop stores each new tenth into $D400. On a PAL machine the mains is 50 Hz.
  const tod = (cra, start) => ciaFixture([0xA9, cra, 0x8D, 0x0E, 0xDC,
    ...(start ? [0xA9, 0x01, 0x8D, 0x0B, 0xDC, 0xA9, 0x00, 0x8D, 0x0A, 0xDC, 0x8D, 0x09, 0xDC, 0x8D, 0x08, 0xDC] : [])],
    (spin, top) => [0xAD, 0x08, 0xDC, 0xCD, 0x08, 0xDC, 0xF0, 0xFB, 0xAD, 0x08, 0xDC, 0x8D, 0x00, 0xD4, 0x4C, top & 0xFF, top >> 8]);
  const gaps = (file) => {
    const t = traceOf(file, ['-n', '60']);
    assert.equal(t.status, 0, t.stderr);
    const w = t.writes.filter((x) => x[1] === 0xD400);
    return { values: w.map((x) => x[2]), gaps: w.slice(1).map((x, i) => x[0] - w[i][0]) };
  };
  assert.deepEqual(gaps(tod(0x80, false)).values, [], 'the clock ran without being started');
  const period = 17734475 / 18 / 50;
  for (const [cra, pulses] of [[0x80, 5], [0x00, 6]]) {
    const got = gaps(tod(cra, true));
    assert.ok(got.values.length >= 8, `CRA $${cra.toString(16)}: ${got.values.length} tenths`);
    assert.deepEqual(got.values.slice(0, 8), [1, 2, 3, 4, 5, 6, 7, 8]);
    for (const g of got.gaps) assert.ok(Math.abs(g - pulses * period) < 20, `CRA $${cra.toString(16)}: a tenth took ${g} cycles`);
  }
});

test('the time-of-day clock carries into the hours, latches on an hours read, and its alarm interrupts on time', { skip }, () => {
  harness();
  const st = (v, reg) => [0xA9, v, 0x8D, reg, 0xDC];
  const ld = (reg, to) => [0xAD, reg, 0xDC, 0x8D, to, 0xD4];
  // 11:59:59.9 AM, then wait for the next tenth: 12:00:00.0 PM, read with the latch on (hours
  // first, tenths last). Then 12 written as AM reads back as PM, and 12 PM as AM.
  const carry = ciaFixture([...st(0x80, 0x0E), ...st(0x11, 0x0B), ...st(0x59, 0x0A), ...st(0x59, 0x09), ...st(0x09, 0x08)],
    (spin, top) => [0xAD, 0x08, 0xDC, 0xCD, 0x08, 0xDC, 0xF0, 0xFB,
      ...ld(0x0B, 0x00), ...ld(0x0A, 0x01), ...ld(0x09, 0x02), ...ld(0x08, 0x03),
      ...st(0x12, 0x0B), ...ld(0x0B, 0x04), ...ld(0x08, 0x05), ...st(0x92, 0x0B), ...ld(0x0B, 0x06), ...ld(0x08, 0x07),
      0x4C, top & 0xFF, top >> 8]);
  const t = traceOf(carry, ['-n', '20']);
  assert.equal(t.status, 0, t.stderr);
  assert.deepEqual(t.writes.filter((w) => w[1] >= 0xD400 && w[1] <= 0xD407).slice(0, 8).map((w) => w[2]),
    [0x92, 0x00, 0x00, 0x00, 0x92, 0x00, 0x12, 0x00]);

  // The alarm one second after the start, CIA 1's alarm interrupt on, JMP * while it runs: the
  // handler stores the ICR into $D400 and the tenths into $D401. Writing the alarm's hours matches
  // the clock's reset time for a moment, as on the chip, so the ICR is read before the mask is set.
  const alarm = ciaFixture([...st(0x80, 0x0E), ...st(0x80, 0x0F), ...st(0x01, 0x0B), ...st(0x00, 0x0A), ...st(0x01, 0x09), ...st(0x00, 0x08),
    ...st(0x00, 0x0F), ...st(0x01, 0x0B), ...st(0x00, 0x0A), ...st(0x00, 0x09), ...st(0x00, 0x08), 0xAD, 0x0D, 0xDC, ...st(0x84, 0x0D), 0x58],
    (spin, top) => [0x4C, top & 0xFF, top >> 8],
    { irq: [0x48, 0xAD, 0x0D, 0xDC, 0x8D, 0x00, 0xD4, 0xAD, 0x08, 0xDC, 0x8D, 0x01, 0xD4, 0x68, 0x40] });
  const a = idleTrace(alarm, ['-n', '100']);
  const hits = a.writes.map((l) => l.split(' ').map((h, i) => parseInt(h, i ? 16 : 10))).filter((w) => w[1] === 0xD400);
  assert.deepEqual(hits.map((w) => w[2]), [0x84], 'one alarm interrupt');
  const period = 17734475 / 18 / 50;
  assert.ok(hits[0][0] > 49 * period && hits[0][0] < 51 * period, `the alarm came at cycle ${hits[0][0]}`);
  assert.ok(a.skipped > 50 * 19656, `only ${a.skipped} cycles skipped`);
  assert.deepEqual(idleTrace(alarm, ['-n', '100', '--no-lazy-cia']).writes, a.writes, 'every cycle ticked');
  assert.deepEqual(idleTrace(alarm, ['-n', '100', '--no-fast-idle']).writes, a.writes, 'no skip');
});

test('an NMI edge just before a 7-cycle instruction is taken', { skip }, () => {
  harness();
  // CIA 2's timer A raises an NMI every 62 cycles while the tune runs INC $2000,X (7 cycles) in a
  // loop, so the edge lands in every cycle of it in turn. The handler counts into $D400.
  const nmi = 0x1075;
  const file = makePsid({ magic: 'RSID', loadInHeader: false, speed: 0, play: 0, songs: 1, initCode: [0x4C, 0x32, 0x10], moreCode: [
    0x78, 0xA9, 0x35, 0x85, 0x01, 0xA9, nmi & 0xFF, 0x8D, 0xFA, 0xFF, 0xA9, nmi >> 8, 0x8D, 0xFB, 0xFF,
    0xA9, 0x7F, 0x8D, 0x0D, 0xDD, 0xA9, 0x3D, 0x8D, 0x04, 0xDD, 0xA9, 0x00, 0x8D, 0x05, 0xDD,
    0xA9, 0x11, 0x8D, 0x0E, 0xDD, 0xA9, 0x81, 0x8D, 0x0D, 0xDD,
    ...Array(8).fill([0xFE, 0x00, 0x20]).flat(), 0x4C, 0x5A, 0x10,
    0x48, 0xEE, 0x31, 0x10, 0xAD, 0x31, 0x10, 0x8D, 0x00, 0xD4, 0xAD, 0x0D, 0xDD, 0x68, 0x40,
  ] });
  // A badline can hold the handler past the next underflow, and the NMI line then never rises.
  const got = traceOf(file, ['-n', '2', '--no-badlines']);
  assert.equal(got.status, 0, got.stderr);
  const counts = got.writes.filter((w) => w[1] === 0xD400);
  assert.ok(counts.length > 500, `${counts.length} NMIs`);
  const gaps = counts.slice(1).map((w, i) => w[0] - counts[i][0]);
  assert.ok(Math.max(...gaps) < 62 + 8, `an NMI was lost: gaps up to ${Math.max(...gaps)} cycles`);
});

test('headers the format description says to reject are rejected', { skip }, () => {
  harness();
  const rsid = run(makePsid({ magic: 'RSID' }), ['-n', '1']); // RSID with a header load address, play address and speed bits
  assert.equal(rsid.status, 3);
  assert.match(rsid.notes[0], /header rejected/);
});

test('the VIC\'s sprite DMA rules: 21 lines, 42 expanded, rule 7a, and the BA windows', { skip }, () => {
  const exe = path.join(dir, 'sprites');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'sprite_test.cpp'), path.join(HOST_DIR, 'SidMachine.cpp'), path.join(HOST_DIR, 'SidSynth.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: sprites/);
});

test('the text canvas sends what changed, row by row', { skip }, () => {
  const exe = path.join(dir, 'canvas');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'canvas_test.cpp'), path.join(HOST_DIR, 'SidCanvas.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: canvas/);
});

test('the keyboard scan gives the keys GETIN would have', { skip }, () => {
  const exe = path.join(dir, 'keys');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'keys_test.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: keys/);
});

test('the visuals see SID 1 as the tune played it', { skip }, () => {
  const exe = path.join(dir, 'state');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'state_test.cpp'), path.join(HOST_DIR, 'SidState.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: SID state/);
});

// Init puts voice 3 on a sawtooth at $1000 with attack 0 and sustain 15; play stores OSC3, OSC3
// through a mirror and ENV3 into registers 0-2, which the rows show. The saw's top byte gains
// $1000 * 19,656 / $10000 = 1,228.5 a PAL frame, so 204 or 205 a row.
test('OSC3 and ENV3 reads come from the SID model, or 3 and 0 with --fixed-reads', { skip }, () => {
  const file = makePsid({
    speed: 0, songs: 1,
    initCode: [0xA9, 0x10, 0x8D, 0x0F, 0xD4, 0xA9, 0xF0, 0x8D, 0x14, 0xD4, 0xA9, 0x21, 0x8D, 0x12, 0xD4, 0x60],
    playCode: [0xAD, 0x1B, 0xD4, 0x8D, 0x00, 0xD4, 0xAD, 0x3B, 0xD4, 0x8D, 0x01, 0xD4, 0xAD, 0x1C, 0xD4, 0x8D, 0x02, 0xD4, 0x60],
  });
  const model = run(file, ['-n', '20']);
  assert.equal(model.status, 0);
  assert.equal(model.rows.length, 20);
  for (let i = 1; i < model.rows.length; i++) {
    assert.ok([204, 205].includes((model.rows[i][0] - model.rows[i - 1][0] + 256) % 256), `row ${i}: ${model.rows[i]}`);
    assert.ok([0, 1].includes((model.rows[i][1] - model.rows[i][0] + 256) % 256), `row ${i}: mirror ${model.rows[i]}`);
    assert.equal(model.rows[i][2], 0xFF, `row ${i}: ENV3`);
  }
  const fixed = run(file, ['-n', '20', '--fixed-reads']);
  assert.ok(fixed.rows.every((r) => r[0] === 3 && r[1] === 3 && r[2] === 0), 'with --fixed-reads');
});

test('saw and triangle on voice 3 read as the chip given: never bit 7 on a 6581, sometimes on an 8580', { skip }, () => {
  const file = makePsid({
    speed: 0, songs: 1,
    initCode: [0xA9, 0xFF, 0x8D, 0x0E, 0xD4, 0x8D, 0x0F, 0xD4, 0xA9, 0x30, 0x8D, 0x12, 0xD4, 0x60],
    playCode: [0xAD, 0x1B, 0xD4, 0x8D, 0x00, 0xD4, 0x60],
  });
  const old = run(file, ['-n', '40']);
  assert.equal(old.status, 0);
  assert.ok(old.rows.every((r) => (r[0] & 0x80) === 0), 'as a 6581');
  const newer = run(file, ['-n', '40', '--chip', '8580']);
  assert.equal(newer.status, 0);
  assert.ok(newer.rows.some((r) => (r[0] & 0x80) !== 0), 'as an 8580');
});

test('a frequency register reads as the note the real chip sounds', { skip }, () => {
  const exe = path.join(dir, 'notes');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'notes_test.cpp'), path.join(HOST_DIR, 'SidNotes.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: notes/);
});

test('the scope draws each voice from the model, through the filter when routed, and sends what changed', { skip }, () => {
  const exe = path.join(dir, 'scope');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'scope_test.cpp'), path.join(HOST_DIR, 'SidScope.cpp'), path.join(HOST_DIR, 'SidSynth.cpp'),
    path.join(HOST_DIR, 'SidFilter.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: scope/);
});

test('a muted voice sounds nothing on the chip while the visuals keep what the tune played', { skip }, () => {
  const exe = path.join(dir, 'mute');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'mute_test.cpp'), path.join(HOST_DIR, 'SidMute.cpp'), path.join(HOST_DIR, 'SidState.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: mute/);
});

test('playback speed steps as the menu player does and retimes the calls, not the writes in them', { skip }, () => {
  const exe = path.join(dir, 'speed');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'speed_test.cpp'), path.join(HOST_DIR, 'SidSpeed.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: speed/);
});

test('a silence plays its full length: its frames are emulated no sooner than a pair that plays, and none counts as an underrun', { skip }, () => {
  const exe = path.join(dir, 'pace');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'pace_test.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: pace/);
});

test('the phase lock starts each call on the real cycle the emulated beam was on, the machine\'s crystal measured', { skip }, () => {
  const exe = path.join(dir, 'lock');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'lock_test.cpp'), path.join(HOST_DIR, 'SidLock.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: lock/);
});

test('a held call lands each write where the whole-hold loop would, and in time unless an interrupt comes late', { skip }, () => {
  const exe = path.join(dir, 'hold');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'hold_test.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: hold$/m);
});

test('the spectrum puts each tone in its band at its level, through the filter and volume', { skip }, () => {
  const exe = path.join(dir, 'spectrum');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'spectrum_test.cpp'), path.join(HOST_DIR, 'SidSpectrum.cpp'), path.join(HOST_DIR, 'SidSynth.cpp'),
    path.join(HOST_DIR, 'SidFilter.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: spectrum/);
});

test('the SID model matches a cycle-by-cycle reference', { skip }, () => {
  const exe = path.join(dir, 'synth');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'synth_test.cpp'), path.join(HOST_DIR, 'SidSynth.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: SID synth/);
});

test('song lengths: the MD5 and a tune\'s line in HVSC\'s database', { skip }, () => {
  const exe = path.join(dir, 'length');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'length_test.cpp'), path.join(HOST_DIR, 'SidLength.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: song lengths/);
});

test('the harness finds a tune\'s lengths by the MD5 of its whole file', { skip }, () => {
  const tune = makePsid({ songs: 3 });
  const bytes = fs.readFileSync(tune);
  const md5 = crypto.createHash('md5').update(bytes).digest('hex');
  // The tune's line comes after 10 KB of others, so the reads cut lines as the host's do.
  const others = Array.from({ length: 200 }, (_, i) => `; /x${i}.sid\r\n${i.toString(16).padStart(32, '0')}=9:59\r\n`).join('');
  const db = path.join(dir, 'Songlengths.md5');
  fs.writeFileSync(db, `[Database]\r\n${others}; /tune.sid\r\n${md5}=0:05.5 1:02\r\n`);
  const found = spawnSync(harness(), [tune, '--songlengths', db], { encoding: 'utf8' });
  assert.equal(found.status, 0, found.stderr);
  assert.match(found.stdout, new RegExp(`^# md5 ${md5}\\r?$`, 'm'));
  assert.match(found.stdout, /^# song 1: 5500 ms\r?\n# song 2: 62000 ms\r?\n# song 3: no length\r?$/m);
  // One byte changed is another tune.
  bytes[bytes.length - 1] ^= 1;
  const changed = path.join(dir, 'changed.sid');
  fs.writeFileSync(changed, bytes);
  assert.match(spawnSync(harness(), [changed, '--songlengths', db], { encoding: 'utf8' }).stdout, /^# not in the database\r?$/m);
});

test('STIL: a tune\'s entry and its folder\'s, a song\'s rows at 40 columns, the HVSC path', { skip }, () => {
  const exe = path.join(dir, 'stil');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'stil_test.cpp'), path.join(HOST_DIR, 'SidStil.cpp'), path.join(HOST_DIR, 'SidCanvas.cpp')],
    { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: stil/);
});

test('the harness pages a tune\'s STIL text, found below the HVSC root or by Songlengths.md5\'s path', { skip }, () => {
  const hvsc = path.join(dir, 'hvsc');
  const folder = path.join(hvsc, 'MUSICIANS', 'T', 'Tester');
  fs.mkdirSync(folder, { recursive: true });
  fs.mkdirSync(path.join(hvsc, 'DOCUMENTS'), { recursive: true });
  const tune = path.join(folder, 'Tune.sid');
  fs.copyFileSync(makePsid({ songs: 3 }), tune);
  const stil = path.join(hvsc, 'DOCUMENTS', 'STIL.txt'), bugs = path.join(hvsc, 'DOCUMENTS', 'BUGlist.txt');
  fs.writeFileSync(stil, '#####\r\n\r\n/MUSICIANS/T/Tester/\r\nCOMMENT: Folder words.\r\n\r\n/MUSICIANS/T/Tester/Tune.sid\r\n' +
    'COMMENT: File words.\r\n(#2)\r\n  TITLE: Second song\r\n\r\n/MUSICIANS/U/Other.sid\r\nCOMMENT: Not this.\r\n');
  fs.writeFileSync(bugs, '# bugs\r\n\r\n/MUSICIANS/T/Tester/Tune.sid\r\n    BUG: Broken.\r\n');
  const rows1 = '# song 1: 5 rows\n1|File words.\n2|\n2|Folder words.\n3|\n3|BUG: Broken.\n';
  const rows2 = '# song 2: 7 rows\n0|TITLE: Second song\n1|\n1|File words.\n2|\n2|Folder words.\n3|\n3|BUG: Broken.\n';
  const inTree = spawnSync(harness(), [tune, '--stil', stil, '--buglist', bugs], { encoding: 'utf8' });
  assert.equal(inTree.status, 0, inTree.stderr);
  const out = inTree.stdout.replace(/\r/g, '');
  assert.match(out, /^# stil path \/MUSICIANS\/T\/Tester\/Tune\.sid \(from below the HVSC root\)$/m);
  assert.ok(out.includes(rows1) && out.includes(rows2), out);
  // A renamed copy elsewhere: found by the path Songlengths.md5 gives for its MD5, and not without it.
  const copy = path.join(dir, 'elsewhere', 'Renamed.sid');
  fs.mkdirSync(path.dirname(copy), { recursive: true });
  fs.copyFileSync(tune, copy);
  const md5 = crypto.createHash('md5').update(fs.readFileSync(tune)).digest('hex');
  const db = path.join(dir, 'stil-lengths.md5');
  fs.writeFileSync(db, `[Database]\r\n; /MUSICIANS/T/Tester/Tune.sid\r\n${md5}=0:10 0:20 0:30\r\n`);
  const byMd5 = spawnSync(harness(), [copy, '--songlengths', db, '--stil', stil, '--buglist', bugs], { encoding: 'utf8' });
  assert.equal(byMd5.status, 0, byMd5.stderr);
  const out2 = byMd5.stdout.replace(/\r/g, '');
  assert.match(out2, /^# stil path \/MUSICIANS\/T\/Tester\/Tune\.sid \(from Songlengths\.md5\)$/m);
  assert.ok(out2.includes(rows1) && out2.includes(rows2), out2);
  assert.match(spawnSync(harness(), [copy, '--stil', stil], { encoding: 'utf8' }).stdout, /^# stil: no HVSC path\r?$/m);
});

test('silence: heard and audible frames from a tune\'s writes', { skip }, () => {
  const exe = path.join(dir, 'silence');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'silence_test.cpp'), path.join(HOST_DIR, 'SidSilence.cpp'), path.join(HOST_DIR, 'SidSynth.cpp')],
    { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: silence/);
});

test('song ends: the length from the first sound, silence, the repeat modes', { skip }, () => {
  const exe = path.join(dir, 'songend');
  const built = spawnSync('c++', ['-std=gnu++17', '-O2', '-Wall', '-Wextra', '-I', HOST_DIR, '-o', exe,
    path.join(import.meta.dirname, 'songend_test.cpp'), path.join(HOST_DIR, 'SidSongEnd.cpp')], { encoding: 'utf8' });
  assert.equal(built.status, 0, built.stderr);
  const ran = spawnSync(exe, { encoding: 'utf8' });
  assert.equal(ran.status, 0, ran.stderr);
  assert.match(ran.stdout, /^PASS: song end/);
});

test('the harness says where a tune sounds and where the host would end it', { skip }, () => {
  // Init: volume 15, a frequency, sustain 15 with release 0, triangle and gate. Play counts its
  // calls and lets the gate go at the 50th.
  const tune = makePsid({
    initCode: [0x4C, 0x32, 0x10],                                         // JMP $1032
    moreCode: [0xA9, 0x0F, 0x8D, 0x18, 0xD4, 0xA9, 0x20, 0x8D, 0x01, 0xD4, // LDA #$0F STA $D418  LDA #$20 STA $D401
      0xA9, 0xF0, 0x8D, 0x06, 0xD4, 0xA9, 0x11, 0x8D, 0x04, 0xD4,         // LDA #$F0 STA $D406  LDA #$11 STA $D404
      0xA9, 0x00, 0x8D, 0x31, 0x10, 0x60],                                // LDA #0 STA count  RTS
    playCode: [0xEE, 0x31, 0x10, 0xAD, 0x31, 0x10, 0xC9, 0x32, 0xD0, 0x05, // INC count  LDA count  CMP #50  BNE +5
      0xA9, 0x10, 0x8D, 0x04, 0xD4, 0x60],                                // LDA #$10 STA $D404  RTS
  });
  const silence = (args) => {
    const out = spawnSync(harness(), [tune, '--silence', ...args], { encoding: 'utf8' }).stdout;
    const heard = /^# heard: first (-?\d+) last (-?\d+) silences (.*?)\r?$/m.exec(out);
    const audible = /^# audible: first (-?\d+) last (-?\d+) silences (.*?)\r?$/m.exec(out);
    const end = /^# length (\d+) ms( \(default\))?: ends after frame (-?\d+); in Song mode, starts again after frame (-?\d+)\r?$/m.exec(out);
    assert.ok(heard && audible && end, out);
    return { heard: heard.slice(1, 4), audible: audible.slice(1, 4), lengthMs: Number(end[1]), defaulted: !!end[2], endAt: Number(end[3]), restartAt: Number(end[4]) };
  };
  const quiet = 201;   // 4 s of PAL frames
  const got = silence(['-n', '400']);
  const [first, last] = got.audible.map(Number);
  assert.ok(first <= 1 && last >= 48 && last <= 52, `audible ${got.audible}`);
  assert.equal(got.audible[2], `${last + 1}:${400 - last - 1}e,`);
  assert.equal(got.heard[1], got.audible[1]);   // release 0 ends within the frame
  assert.equal(got.lengthMs, 180000);
  assert.ok(got.defaulted);
  assert.equal(got.endAt, last + 1 + quiet);     // no length: the silence ends it
  assert.equal(got.restartAt, last + 1 + quiet);
  // With a length of a minute it plays to that, silent or not.
  const timed = silence(['-n', '3100', '--length', '60000']);
  assert.equal(timed.lengthMs, 60000);
  assert.ok(!timed.defaulted);
  assert.equal(timed.endAt, Math.ceil(60000 * 985248 / 19656000));
});
