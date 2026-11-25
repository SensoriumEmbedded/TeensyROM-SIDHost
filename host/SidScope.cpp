// SPDX-License-Identifier: MIT
// See SidScope.h.
#include <string.h>
#include "SidScope.h"
// Thread-mode drawing: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

enum : uint32_t { CyclesPerNoiseSample = 16, StepFraction = 22 };

// Whether waveform bits `waves` (the control register's top four) draw as a tone over a period:
// one of triangle, saw and pulse, or on an 8580 a combination of them.
static FLASHMEM bool sidTraceTone(uint8_t waves, SidSynth::Chip chip)
{
   if (!waves || (waves & 8)) return false;
   return !(waves & (waves - 1)) || chip == SidSynth::Mos8580;
}

// The phase a voice at freq gains a sample, with two of window's periods across the trace, in
// 2^-StepFraction units. Rounded up, so a sample due exactly on a period's start lands on it, not
// one unit before the end of the period before. freq << 47 and a sample's multiple of the step
// both stay under 2^64.
static FLASHMEM uint64_t phaseStep(uint16_t freq, uint32_t window)
{
   const uint64_t d = (uint64_t)window * SidTraceWidth;
   return (((uint64_t)freq << (25 + StepFraction)) + d - 1) / d;
}

// An output byte scaled by the envelope about the middle, as the chip's DAC centers it, to a row.
static FLASHMEM uint8_t rowOf(uint8_t out, uint8_t level)
{
   const int32_t a = ((int32_t)out - 128) * level / 255;
   return (uint8_t)(((127 - a) * SidTraceHeight) >> 8);
}

// osc() reads the voice's registers, its accumulator, its noise register and its ring source's
// accumulator. A copy of the model gets those set for each sample and is asked.
FLASHMEM void sidTrace(const SidSynth &model, uint8_t v, uint8_t out[SidTraceWidth])
{
   SidSynth s = model;
   SidSynth::Voice &x = s.voice[v];
   SidSynth::Voice &src = s.voice[SidSynth::source(v)];
   const uint8_t level = x.level;
   const bool test = x.control & SidSynth::Test;
   const uint8_t waves = x.control >> 4;
   if (waves == 8)
   {
      uint32_t clocked = 0;
      for (uint16_t i = 0; i < SidTraceWidth; i++)
      {
         const uint32_t clocks = test ? 0 : (uint32_t)(((uint64_t)i * CyclesPerNoiseSample * x.freq + 0x80000) >> 20);
         for (; clocked < clocks; clocked++) x.noise = SidSynth::clockNoise(x.noise);
         out[i] = rowOf(s.osc(v), level);
      }
      return;
   }
   if (!sidTraceTone(waves, s.chip))
   {
      memset(out, rowOf(128, level), SidTraceWidth);
      return;
   }
   // Two periods over the width: phase steps 2^25 / SidTraceWidth a sample at the window's
   // frequency. The source starts at phase 0 too; it rises (and syncs) halfway through each of
   // its periods.
   const bool sync = (x.control & SidSynth::Sync) && !(src.control & SidSynth::Test) && src.freq;
   const uint32_t window = sync ? src.freq : x.freq;
   if (test || !window)
   {
      x.acc = src.acc = 0;
      memset(out, rowOf(s.osc(v), level), SidTraceWidth);
      return;
   }
   const uint64_t xStep = phaseStep(x.freq, window);
   const uint64_t srcStep = (src.control & SidSynth::Test) ? 0 : phaseStep(src.freq, window);
   // Synced, the voice's phase per unit of its source's since the rise, in 2^24ths, rounded up.
   const uint64_t ratio = sync ? (((uint64_t)x.freq << 24) + src.freq - 1) / src.freq : 0;
   for (uint16_t i = 0; i < SidTraceWidth; i++)
   {
      const uint64_t srcAcc = (i * srcStep) >> StepFraction;
      if (sync && srcAcc >= 0x800000)
      {
         const uint64_t rise = 0x800000 + ((srcAcc - 0x800000) & ~0xFFFFFFull);
         x.acc = (uint32_t)((((srcAcc - rise) * ratio) >> 24) & 0xFFFFFF);
      }
      else x.acc = (uint32_t)(((i * xStep) >> StepFraction) & 0xFFFFFF);
      src.acc = (uint32_t)(srcAcc & 0xFFFFFF);
      out[i] = rowOf(s.osc(v), level);
   }
}

// Only what the voice's waveform reads: a vibrato on a voice with no waveform, or a pulse-width
// sweep on a saw, traces nothing new.
FLASHMEM SidTraceKey sidTraceKey(const SidSynth &model, uint8_t v)
{
   const SidSynth::Voice &x = model.voice[v], &src = model.voice[SidSynth::source(v)];
   SidTraceKey k{};
   k.control = x.control;
   k.level = x.level;
   const uint8_t waves = x.control >> 4;
   if (waves != 8 && !sidTraceTone(waves, model.chip)) return k;
   k.freq = x.freq;
   if (waves & 4) k.pw = x.pw;
   if (waves == 8) k.noise = x.noise;
   else if (x.control & (SidSynth::Ring | SidSynth::Sync))
   {
      k.srcFreq = src.freq;
      k.srcControl = src.control;
   }
   return k;
}

FLASHMEM void SidPlot::init(const SidPlotMem &mem)
{
   m_ = mem;
   memset(m_.cells, 0, Bytes);
   invalidate();
}

FLASHMEM void SidPlot::glyph(uint8_t i, const uint8_t rows[8])
{
   memcpy(m_.cells + (GlyphCode - FirstCode + i) * 8, rows, 8);
}

FLASHMEM void SidPlot::draw(uint8_t lane, const uint8_t ys[SidTraceWidth])
{
   for (uint8_t col = 0; col < Cols; col++) memset(column(lane, col), 0, SidTraceHeight);
   uint8_t prev = ys[0] < SidTraceHeight ? ys[0] : SidTraceHeight - 1;
   for (uint16_t x = 0; x < SidTraceWidth; x++)
   {
      const uint8_t y = ys[x] < SidTraceHeight ? ys[x] : SidTraceHeight - 1;
      const uint8_t lo = y < prev ? y : prev, hi = y < prev ? prev : y;
      uint8_t *pixels = column(lane, (uint8_t)(x >> 3));
      for (uint8_t r = lo; r <= hi; r++) pixels[r] |= (uint8_t)(0x80 >> (x & 7));
      prev = y;
   }
}

// The kept code's bytes are the ROM's shape the stub copied: a span never covers them.
FLASHMEM size_t SidPlot::diff(SidSpan *out, size_t max, uint8_t gap)
{
   size_t n = 0;
   uint8_t *stage = m_.stage;
   int start = -1, last = -1;
   for (uint16_t i = 0; i <= Bytes; i++)
   {
      const bool kept = i >= KeptAt && i < KeptAt + 8;
      const bool changed = i < Bytes && !kept && (unknown_ || m_.cells[i] != m_.sent[i]);
      if (start >= 0 && (i == Bytes || kept || (changed && i - last - 1 > gap)))
      {
         if (n == max) return n;
         const uint16_t len = (uint16_t)(last - start + 1);
         memcpy(stage, m_.cells + start, len);
         out[n++] = {(uint16_t)(Addr + start), len, stage};
         stage += len;
         start = -1;
      }
      if (changed) { if (start < 0) start = i; last = i; }
   }
   return n;
}

// Unknown cells go as two spans, the one before the kept code and the one after; spans are
// recorded in the order diff made them, so the second sent means both were.
FLASHMEM void SidPlot::sent(const SidSpan *spans, size_t n)
{
   for (size_t i = 0; i < n; i++)
   {
      const uint16_t at = spans[i].addr - Addr;
      memcpy(m_.sent + at, spans[i].data, spans[i].len);
      if (at == KeptAt + 8 && at + spans[i].len == Bytes) unknown_ = false;
   }
}
