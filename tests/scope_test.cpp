// SPDX-License-Identifier: MIT
// The scope (host/SidScope.h): trace shapes from the model's registers, through the filter for a
// routed voice, the plotter's cells, and the spans its diff hands the bus, against a copy of the
// C64's character set.
// Build: c++ -std=gnu++17 -I host tests/scope_test.cpp host/SidScope.cpp host/SidSynth.cpp host/SidFilter.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SidScope.h"

enum : uint16_t { W = SidTraceWidth };
enum : uint8_t { Mid = 7, Top = 0, Bottom = SidTraceHeight - 1 };

// Voice v on `control` at `freq`, gated with attack 0 and sustain 15, run until the envelope
// holds at 0xFF.
static SidSynth voiceOn(uint8_t v, uint8_t control, uint16_t freq, uint16_t pw = 0x800)
{
   SidSynth s;
   s.reset(0);
   const uint8_t r = v * 7;
   s.write(r + 0, (uint8_t)freq, 0);
   s.write(r + 1, (uint8_t)(freq >> 8), 0);
   s.write(r + 2, (uint8_t)pw, 0);
   s.write(r + 3, (uint8_t)(pw >> 8), 0);
   s.write(r + 5, 0x00, 0);
   s.write(r + 6, 0xF0, 0);
   s.write(r + 4, control | SidSynth::Gate, 1);
   s.run(5000);
   assert(s.voice[v].level == 0xFF);
   return s;
}

static void trace(const SidSynth &s, uint8_t v, uint8_t *ys) { sidTrace(s, v, ys); }

static void traces()
{
   uint8_t ys[W], again[W];

   // Saw: two ramps from the bottom to the top, whatever the frequency.
   static const uint16_t SawFreqs[] = {0x0100, 0x1CD6, 0xFFFF};
   for (const uint16_t freq : SawFreqs)
   {
      trace(voiceOn(0, 0x20, freq), 0, ys);
      assert(ys[0] == Bottom && ys[W / 2] == Bottom);
      assert(ys[W / 2 - 1] == Top && ys[W - 1] == Top);
      for (uint16_t i = 1; i < W; i++)
         if (i != W / 2) assert(ys[i] <= ys[i - 1]);
   }

   // Pulse: high (top) for the part of each period the width leaves, low before it.
   trace(voiceOn(1, 0x40, 0x2000, 0x800), 1, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == ((i % (W / 2)) >= W / 4 ? Top : Bottom));
   trace(voiceOn(1, 0x40, 0x2000, 0x400), 1, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == ((i % (W / 2)) >= W / 8 ? Top : Bottom));

   // Triangle: bottom at the start of each period, top in its middle.
   trace(voiceOn(2, 0x10, 0x0800), 2, ys);
   assert(ys[0] == Bottom && ys[W / 4] == Top && ys[W / 2] == Bottom && ys[3 * W / 4] == Top);

   // The envelope scales about the middle: released to 0, a flat line there; halfway, half the swing.
   SidSynth s = voiceOn(0, 0x20, 0x1000);
   s.voice[0].level = 0;
   trace(s, 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Mid);
   s.voice[0].level = 0x80;
   trace(s, 0, ys);
   uint8_t lo = 255, hi = 0;
   for (uint16_t i = 0; i < W; i++) { lo = ys[i] < lo ? ys[i] : lo; hi = ys[i] > hi ? ys[i] : hi; }
   assert(lo >= 3 && lo <= 4 && hi >= 11 && hi <= 12);

   // No waveform, or a combination, reads 0 in the model: a flat line in the middle.
   trace(voiceOn(0, 0x00, 0x1000), 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Mid);
   trace(voiceOn(0, 0x30, 0x1000), 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Mid);
   // On an 8580 a combination draws as the AND of its parts: saw and triangle at the bottom for
   // most of each period, up where the saw's top half meets the triangle's falling one.
   SidSynth chip = voiceOn(0, 0x30, 0x1000);
   chip.chip = SidSynth::Mos8580;
   trace(chip, 0, ys);
   unsigned up = 0;
   for (uint16_t i = 0; i < W; i++) up += ys[i] < Mid;
   assert(up > W / 8 && up < W / 2);
   chip.write(0, 0x55, chip.oscAt + 1);   // and its key now follows the frequency
   const SidSynth before = chip;
   chip.write(1, 0x20, chip.oscAt + 2);
   assert(sidTraceKey(before, 0) != sidTraceKey(chip, 0));
   // Noise with anything draws flat on either chip.
   chip.write(4, 0x90 | SidSynth::Gate, chip.oscAt + 3);
   trace(chip, 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Mid);

   // The test bit holds the oscillator at 0: a saw flat at the bottom, a pulse flat at the top.
   trace(voiceOn(0, 0x20 | SidSynth::Test, 0x1000), 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Bottom);
   trace(voiceOn(0, 0x40 | SidSynth::Test, 0x1000), 0, ys);
   for (uint16_t i = 0; i < W; i++) assert(ys[i] == Top);

   // Hard sync: voice 1 (synced by voice 0) at three times voice 0's frequency. The window is two
   // of voice 0's periods; voice 1's saw resets where voice 0 rises, halfway through each.
   s = voiceOn(1, 0x20 | SidSynth::Sync, 0x3000);
   s.write(0, 0x00, 6000);
   s.write(1, 0x10, 6000);   // voice 0 at $1000, no waveform
   trace(s, 1, ys);
   static const uint16_t Rises[] = {W / 4, 3 * W / 4};
   for (const uint16_t rise : Rises)
   {
      assert(ys[rise] == Bottom);
      assert(ys[rise - 1] != Bottom);
   }
   // Unsynced, the same voice draws two of its own periods: a ramp ends only at the middle.
   s.write(11, 0x20 | SidSynth::Gate, 6001);
   trace(s, 1, again);
   assert(again[W / 4] != Bottom && again[W / 2] == Bottom);

   // Ring: voice 2's triangle with voice 1 at its frequency inverts where voice 1's bit 23 is set,
   // which turns it into a ramp at twice the rate.
   s = voiceOn(2, 0x10, 0x1000);
   s.write(7, 0x00, 6000);
   s.write(8, 0x10, 6000);
   trace(s, 2, again);
   s.write(18, 0x10 | SidSynth::Ring | SidSynth::Gate, 6001);
   trace(s, 2, ys);
   assert(memcmp(ys, again, W) != 0);
   for (uint16_t i = 1; i < W; i++)
      if (i % (W / 4)) assert(ys[i] <= ys[i - 1]);

   // Noise: the register's output, stepping about once a sample at $FFFF; starting from the
   // model's register, so the same state draws the same trace and a clocked one another.
   s = voiceOn(0, 0x80, 0xFFFF);
   trace(s, 0, ys);
   trace(s, 0, again);
   assert(memcmp(ys, again, W) == 0);
   unsigned changes = 0;
   for (uint16_t i = 1; i < W; i++) changes += ys[i] != ys[i - 1];
   assert(changes > W / 3);
   s.run(s.oscAt + 1000);
   trace(s, 0, again);
   assert(memcmp(ys, again, W) != 0);
   // At frequency 0 the register does not move: a flat line.
   s = voiceOn(0, 0x80, 0x0000);
   trace(s, 0, ys);
   for (uint16_t i = 1; i < W; i++) assert(ys[i] == ys[0]);

   // A held noise register: the phase moves, the register stays, and so does the trace.
   s = voiceOn(0, 0x80, 0xFFFF);
   s.noiseHeld = 1;
   const uint32_t noise = s.voice[0].noise, acc = s.voice[0].acc;
   s.run(s.oscAt + 1000);
   assert(s.voice[0].noise == noise && s.voice[0].acc != acc);
   s.noiseHeld = 0;
   s.run(s.oscAt + 1000);
   assert(s.voice[0].noise != noise);
}

// The key: the same registers and level at another phase are the same key and the same trace;
// a register the waveform reads changes it, one it does not read leaves it.
static void keys()
{
   uint8_t ys[W], again[W];
   SidSynth s = voiceOn(1, 0x40, 0x1234, 0x800), t = s;
   t.run(t.oscAt + 777);
   assert(t.voice[1].acc != s.voice[1].acc && sidTraceKey(s, 1) == sidTraceKey(t, 1));
   trace(s, 1, ys);
   trace(t, 1, again);
   assert(memcmp(ys, again, W) == 0);
   t.write(9, 0x55, t.oscAt + 1);   // pulse width $855
   assert(sidTraceKey(s, 1) != sidTraceKey(t, 1));

   s = voiceOn(1, 0x20, 0x1234, 0x800);
   t = s;
   t.write(9, 0x55, t.oscAt + 1);   // a saw does not read the pulse width
   assert(sidTraceKey(s, 1) == sidTraceKey(t, 1));
   t.write(0, 0x55, t.oscAt + 2);   // nor its source's frequency, unsynced and unringed
   assert(sidTraceKey(s, 1) == sidTraceKey(t, 1));
   t.write(11, 0x20 | SidSynth::Sync | SidSynth::Gate, t.oscAt + 3);
   assert(sidTraceKey(s, 1) != sidTraceKey(t, 1));
   s = t;
   t.write(0, 0x66, t.oscAt + 4);   // synced, it does
   assert(sidTraceKey(s, 1) != sidTraceKey(t, 1));
   s = t;
   t.voice[1].level = 0x40;
   assert(sidTraceKey(s, 1) != sidTraceKey(t, 1));
}

enum : uint32_t { PalHz = 985248 };

static uint8_t rowMin(const uint8_t *ys) { uint8_t m = 255; for (uint16_t i = 0; i < W; i++) m = ys[i] < m ? ys[i] : m; return m; }
static uint8_t rowMax(const uint8_t *ys) { uint8_t m = 0; for (uint16_t i = 0; i < W; i++) m = ys[i] > m ? ys[i] : m; return m; }

// The filter's state after `periods` periods of a square wave from (ic1, ic2).
static void squarePeriods(SidFilter &f, unsigned periods, uint16_t period)
{
   for (unsigned i = 0; i < periods * period; i++) f.step(i % period < period / 3 ? 100.0f : -100.0f, SidFilter::Lp);
}

// A routed voice draws as the filter puts it out; anything else draws as it did before the filter.
static void filtered()
{
   uint8_t ys[W], plain[W];

   // Not routed, or routed with no pass band: the plain trace, byte for byte, for each kind of trace.
   static const uint8_t Controls[] = {0x20, 0x40, 0x80, 0x00, 0x20 | SidSynth::Test};
   for (const uint8_t control : Controls)
   {
      const SidSynth s = voiceOn(0, control, 0x1000, 0x300);
      trace(s, 0, plain);
      SidTraceFilter f{PalHz, 0x100, 15, 0x06, SidFilter::Lp | SidFilter::Hp};   // voices 2 and 3 routed
      sidTrace(s, 0, ys, &f);
      assert(memcmp(ys, plain, W) == 0);
      f.routing = 0x01;
      f.mode = 0x80 | 0x0F;   // voice 3 off and the volume, no pass band
      sidTrace(s, 0, ys, &f);
      assert(memcmp(ys, plain, W) == 0);
   }

   // Low pass with the cutoff far above a 50 Hz pulse: within a row of the plain trace, but for the
   // two samples after each edge, which it rounds.
   SidSynth s = voiceOn(0, 0x40, 0x0353);
   trace(s, 0, plain);
   SidTraceFilter f{PalHz, 0x7FF, 0, 0x01, SidFilter::Lp};
   sidTrace(s, 0, ys, &f);
   for (uint16_t i = 0; i < W; i++)
   {
      const uint16_t sinceEdge = i % (W / 4);
      if (sinceEdge >= 2) assert(ys[i] + 1 >= plain[i] && ys[i] <= plain[i] + 1);
   }
   assert(memcmp(ys, plain, W) != 0);

   // Low pass far below a pulse's pitch: only its mean is left, in the middle.
   s = voiceOn(0, 0x40, 0x4000);
   f.cutoff = 0;
   sidTrace(s, 0, ys, &f);
   assert(rowMin(ys) >= Mid - 1 && rowMax(ys) <= Mid + 1);

   // High pass far below the pitch takes the mean out: a pulse low for 3/4 of each period draws
   // its low part at the bottom plain, and through the filter at its distance below the mean, a
   // quarter of the swing under the middle.
   s = voiceOn(0, 0x40, 0x4000, 0xC00);
   trace(s, 0, plain);
   unsigned atBottom = 0;
   for (uint16_t i = 0; i < W; i++) atBottom += plain[i] == Bottom;
   assert(atBottom == 3 * W / 4);
   f.mode = SidFilter::Hp;
   sidTrace(s, 0, ys, &f);
   assert(rowMax(ys) <= Mid + 5 && rowMin(ys) == Top);

   // Band pass on a saw: a swing both ways after each reset, then it settles to the middle.
   s = voiceOn(0, 0x20, 0x1000);
   f = {PalHz, 0x0A0, 15, 0x01, SidFilter::Bp};
   sidTrace(s, 0, ys, &f);
   assert(rowMax(ys) == Bottom && rowMin(ys) <= Mid - 4 && ys[W / 2 - 1] >= Mid - 1 && ys[W / 2 - 1] <= Mid + 1);

   // Resonance: a low pass near a pulse's edges rings past the plain trace's top and bottom, so it
   // leaves them for a few samples after each edge.
   s = voiceOn(0, 0x40, 0x1000);
   f = {PalHz, 0x200, 15, 0x01, SidFilter::Lp};
   sidTrace(s, 0, ys, &f);
   unsigned off = 0;
   for (uint16_t i = W / 4 + 8; i < W / 2; i++) off += ys[i] != Top;
   assert(off > 0);
   f.resonance = 0;
   sidTrace(s, 0, plain, &f);
   assert(memcmp(ys, plain, W) != 0);

   // A tone's two periods draw the same: the filter starts from the state its period returns to,
   // not from rest, which would draw the first period settling.
   static const struct { uint8_t control; uint16_t freq, cutoff; uint8_t resonance, mode; } Periodic[] = {
      {0x40, 0x1000, 0x200, 15, SidFilter::Lp}, {0x20, 0x4000, 0x000, 0, SidFilter::Lp},
      {0x10, 0x0800, 0x080, 8, SidFilter::Bp}, {0x40, 0x0400, 0x040, 0, SidFilter::Hp}};
   for (const auto &c : Periodic)
   {
      s = voiceOn(0, c.control, c.freq);
      f = {PalHz, c.cutoff, c.resonance, 0x01, c.mode};
      sidTrace(s, 0, ys, &f);
      assert(memcmp(ys, ys + W / 2, W / 2) == 0);
   }
   // Ringed: with its source at its own frequency, the same; at 1.5 times it, the trace's two
   // periods differ, and the filter starts where the whole trace comes round to. Its start then
   // matches a trace started from rest and run twice over, the second time.
   f = {PalHz, 0x100, 15, 0x04, SidFilter::Lp};
   s = voiceOn(2, 0x10 | SidSynth::Ring, 0x1000);
   s.write(7, 0x00, 6000);
   s.write(8, 0x10, 6000);
   sidTrace(s, 2, ys, &f);
   assert(memcmp(ys, ys + W / 2, W / 2) == 0);
   s.write(8, 0x18, 6001);
   sidTrace(s, 2, plain);
   assert(memcmp(plain, plain + W / 2, W / 2) != 0);
   sidTrace(s, 2, ys, &f);
   {
      uint8_t raw[W];
      for (uint16_t i = 0; i < W; i++) raw[i] = (uint8_t)(128 + (((int)Bottom - plain[i]) * 255 / Bottom - 128));
      SidFilter g;
      g.set(f.cutoff, f.resonance, (float)0x1000 * PalHz * (W / 2) / (1 << 24));
      for (unsigned pass = 0; pass < 40; pass++)
         for (uint16_t i = 0; i < W; i++) g.step((float)raw[i] - 128, f.mode);
      const float y = g.step((float)raw[0] - 128, f.mode);
      const int a = y >= 127 ? 127 : y <= -128 ? -128 : (int)(y < 0 ? y - 0.5f : y + 0.5f);
      assert(ys[0] + 1 >= (uint8_t)(((127 - a) * SidTraceHeight) >> 8) && ys[0] <= (uint8_t)(((127 - a) * SidTraceHeight) >> 8) + 1);
   }

   // Every trace stays inside the lane, at any setting.
   for (unsigned round = 0; round < 400; round++)
   {
      s = voiceOn(0, (uint8_t)(0x10 << (round % 4)), (uint16_t)(round * 163 + 1), (uint16_t)(round * 9));
      f = {round & 1 ? (uint32_t)PalHz : 1022727u, (uint16_t)(round * 37 % 2048), (uint8_t)(round % 16), 0x01, (uint8_t)(0x10 << (round % 3) | (round & 0x40))};
      sidTrace(s, 0, ys, &f);
      assert(rowMax(ys) < SidTraceHeight);
   }

   // Noise: the same state draws the same, and a low cutoff narrows its swing.
   s = voiceOn(0, 0x80, 0x8000);
   f = {PalHz, 0x7FF, 0, 0x01, SidFilter::Lp};
   sidTrace(s, 0, plain, &f);
   sidTrace(s, 0, ys, &f);
   assert(memcmp(ys, plain, W) == 0);
   f.cutoff = 0x020;
   sidTrace(s, 0, ys, &f);
   assert(rowMax(ys) - rowMin(ys) < rowMax(plain) - rowMin(plain));

   // The steady state: one more period from it comes back to it, at a cutoff near the period's
   // rate and far below it, where the solve's double matters.
   static const struct { uint16_t cutoff; uint8_t resonance; float rate; } Steady[] = {
      {0x200, 15, 124 * 250.0f}, {0x000, 0, 124 * 4000.0f}, {0x7FF, 15, 124 * 60.0f}};
   for (const auto &c : Steady)
   {
      SidFilter g;
      g.set(c.cutoff, c.resonance, c.rate);
      squarePeriods(g, 1, 124);
      g.steady(124);
      const float ic1 = g.ic1, ic2 = g.ic2;
      squarePeriods(g, 1, 124);
      assert(g.ic1 > ic1 - 0.01f && g.ic1 < ic1 + 0.01f && g.ic2 > ic2 - 0.01f && g.ic2 < ic2 + 0.01f);
      // Without it, the start is far from where the input settles at a low cutoff.
      SidFilter cold;
      cold.set(c.cutoff, c.resonance, c.rate);
      squarePeriods(cold, 200, 124);
      assert(cold.ic2 > ic2 - 0.1f && cold.ic2 < ic2 + 0.1f);
   }

   // The key: an unrouted voice's ignores the filter's registers, a routed one's follows them, but
   // not at level 0 or with no waveform, where it draws flat whatever the filter does.
   {
      SidTraceFilter a{PalHz, 0x100, 4, 0x01, SidFilter::Lp}, b = a;
      b.cutoff = 0x300;
      SidSynth quiet = voiceOn(0, 0x20, 0x1000);
      quiet.voice[0].level = 0;
      assert(sidTraceKey(quiet, 0, &a) == sidTraceKey(quiet, 0, &b));
      quiet = voiceOn(0, 0x00, 0x1000);
      assert(sidTraceKey(quiet, 0, &a) == sidTraceKey(quiet, 0, &b));
   }
   s = voiceOn(0, 0x20, 0x1000);
   SidTraceFilter a{PalHz, 0x100, 4, 0x02, SidFilter::Lp}, b = a;
   b.cutoff = 0x101;
   b.resonance = 5;
   b.mode = SidFilter::Hp;
   assert(sidTraceKey(s, 0, &a) == sidTraceKey(s, 0, &b) && sidTraceKey(s, 0, &a) == sidTraceKey(s, 0));
   a.routing = b.routing = 0x01;
   b = a;
   b.cutoff = 0x101;
   assert(sidTraceKey(s, 0, &a) != sidTraceKey(s, 0, &b));
   b = a;
   b.resonance = 5;
   assert(sidTraceKey(s, 0, &a) != sidTraceKey(s, 0, &b));
   b = a;
   b.mode = SidFilter::Lp | SidFilter::Bp;
   assert(sidTraceKey(s, 0, &a) != sidTraceKey(s, 0, &b));
   b = a;
   b.mode = SidFilter::Lp | 0x8F;   // voice 3 off and the volume: not what it draws from
   assert(sidTraceKey(s, 0, &a) == sidTraceKey(s, 0, &b));
}

static uint8_t cells[SidPlot::Bytes], sentCells[SidPlot::Bytes], stage[SidPlot::Bytes];
static SidSpan spans[4096];
static uint8_t charset[0x800];   // the C64's character set at $2000, as the spans leave it

static size_t sendAll(SidPlot &p, size_t max = sizeof spans / sizeof spans[0])
{
   const size_t n = p.diff(spans, max);
   for (size_t i = 0; i < n; i++)
   {
      assert(spans[i].addr >= SidPlot::Addr && spans[i].addr + spans[i].len <= SidPlot::Addr + SidPlot::Bytes);
      memcpy(charset + spans[i].addr - SidPlot::CharsetAddr, spans[i].data, spans[i].len);
   }
   p.sent(spans, n);
   return n;
}

// Every pixel as the C64 draws it from `charset` and the cell codes, against the plotter's.
static void checkShown(const SidPlot &p)
{
   for (uint8_t lane = 0; lane < SidPlot::Lanes; lane++)
      for (uint16_t x = 0; x < W; x++)
         for (uint8_t y = 0; y < SidTraceHeight; y++)
         {
            const uint8_t code = SidPlot::code(lane, (uint8_t)(x / 8), y / 8);
            const bool lit = charset[code * 8 + y % 8] & (0x80 >> (x % 8));
            assert(lit == p.pixel(lane, x, y));
         }
}

static void plotter()
{
   // The codes: every cell its own, from $40 up, never the kept $64, both rows of a column in a row.
   bool used[256] = {};
   for (uint8_t lane = 0; lane < SidPlot::Lanes; lane++)
      for (uint8_t col = 0; col < SidPlot::Cols; col++)
      {
         assert(SidPlot::code(lane, col, 1) == SidPlot::code(lane, col, 0) + 1);
         for (uint8_t row = 0; row < SidPlot::Rows; row++)
         {
            const uint8_t c = SidPlot::code(lane, col, row);
            assert(c >= SidPlot::FirstCode && c < SidPlot::GlyphCode && c != SidPlot::KeptCode && !used[c]);
            used[c] = true;
         }
      }

   for (uint16_t i = 0; i < sizeof charset; i++) charset[i] = (uint8_t)(i * 37 + 11);   // the ROM's shapes, stand-ins
   const uint8_t kept[8] = {charset[0x320], charset[0x321], charset[0x322], charset[0x323],
                            charset[0x324], charset[0x325], charset[0x326], charset[0x327]};
   SidPlot p;
   p.init({cells, sentCells, stage});
   uint8_t glyphs[SidPlot::Glyphs][8];
   for (uint8_t i = 0; i < SidPlot::Glyphs; i++)
   {
      for (uint8_t r = 0; r < 8; r++) glyphs[i][r] = (uint8_t)(0x81 + i * 8 + r);
      p.glyph(i, glyphs[i]);
   }
   const auto glyphsShown = [&] { return memcmp(charset + SidPlot::GlyphCode * 8, glyphs, sizeof glyphs) == 0; };

   // Unknown after init: every cell and glyph, in two spans around the kept code, which is never
   // written.
   size_t n = sendAll(p);
   assert(n == 2 && spans[0].addr == SidPlot::Addr && spans[0].len == SidPlot::KeptAt);
   assert(spans[1].addr == SidPlot::Addr + SidPlot::KeptAt + 8 && spans[1].addr + spans[1].len == SidPlot::Addr + SidPlot::Bytes);
   assert(memcmp(charset + SidPlot::KeptCode * 8, kept, 8) == 0);
   assert(glyphsShown() && SidPlot::Addr + SidPlot::Bytes <= SidPlot::CharsetAddr + 0x800);
   assert(p.diff(spans, 4096) == 0);
   checkShown(p);

   // A flat line in the middle of lane 1: one pixel row across, nothing else.
   uint8_t ys[W];
   memset(ys, Mid, W);
   p.draw(1, ys);
   for (uint16_t x = 0; x < W; x++)
      for (uint8_t y = 0; y < SidTraceHeight; y++) assert(p.pixel(1, x, y) == (y == Mid));
   sendAll(p);
   checkShown(p);
   assert(p.diff(spans, 4096) == 0);   // drawn again the same: nothing to send
   p.draw(1, ys);
   assert(p.diff(spans, 4096) == 0);

   // Top to bottom and back each sample: every column filled, the vertical runs join them.
   for (uint16_t x = 0; x < W; x++) ys[x] = x & 1 ? Bottom : Top;
   p.draw(2, ys);
   for (uint16_t x = 1; x < W; x++)
      for (uint8_t y = 0; y < SidTraceHeight; y++) assert(p.pixel(2, x, y));
   // A step joins at the column it happens in.
   for (uint16_t x = 0; x < W; x++) ys[x] = x < 100 ? 2 : 12;
   p.draw(0, ys);
   for (uint8_t y = 0; y < SidTraceHeight; y++) assert(p.pixel(0, 100, y) == (y >= 2 && y <= 12));
   assert(p.pixel(0, 99, 2) && !p.pixel(0, 99, 3) && p.pixel(0, 101, 12) && !p.pixel(0, 101, 11));
   sendAll(p);
   checkShown(p);

   // One pixel: one byte, at its cell's address.
   ys[200] = 13;
   p.draw(0, ys);
   n = p.diff(spans, 4096);
   assert(n == 1 && spans[0].len == 1);
   assert(spans[0].addr == SidPlot::CharsetAddr + SidPlot::code(0, 200 / 8, 1) * 8 + 13 % 8);
   charset[spans[0].addr - SidPlot::CharsetAddr] = spans[0].data[0];
   p.sent(spans, n);

   // Random traces, sent with a span limit, until the C64's copy matches: the kept code untouched.
   srand(7);
   for (unsigned round = 0; round < 200; round++)
   {
      const uint8_t lane = (uint8_t)(rand() % SidPlot::Lanes);
      for (uint16_t x = 0; x < W; x++) ys[x] = (uint8_t)(rand() % 3 ? (x ? ys[x - 1] : (uint8_t)Mid) : rand() % SidTraceHeight);
      p.draw(lane, ys);
      if (round % 3) { sendAll(p, 1 + rand() % 4); continue; }
      while (sendAll(p, 1 + rand() % 4)) ;
      checkShown(p);
   }
   assert(memcmp(charset + SidPlot::KeptCode * 8, kept, 8) == 0 && glyphsShown());

   // Unknown again (the stub restarted): everything goes again, and a cut-off send leaves it unknown.
   p.invalidate();
   n = p.diff(spans, 1);
   assert(n == 1);
   p.sent(spans, n);
   assert(p.diff(spans, 4096) == 2);
   memset(charset + SidPlot::GlyphCode * 8, 0, sizeof glyphs);   // the stub's copy of the ROM over them
   sendAll(p);
   assert(p.diff(spans, 4096) == 0 && glyphsShown());
}

int main()
{
   traces();
   keys();
   filtered();
   plotter();
   printf("PASS: scope\n");
   return 0;
}
