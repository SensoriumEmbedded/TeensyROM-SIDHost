// SPDX-License-Identifier: MIT
//
// The SID's oscillators and envelopes, as far as its read registers show them: OSC3, the top
// eight bits of voice 3's waveform output, and ENV3, voice 3's envelope level. The state
// follows the chip lazily: the oscillators, and each envelope, keep their own time, and a write
// or a read brings only what it touches up to that cycle, by arithmetic between the events that
// change it (a sync, a noise clock, an envelope step). The accumulators are always kept; the
// noise registers and envelopes only of the voices asked for.
//
// Combined waveforms depend on the chip, which `chip` says (the host finds it at start-up). A
// 6581's read 0: its outputs pull each other down to nearly nothing. An 8580's do not, and tunes
// test for one or the other that way; the model answers them as the AND of the waveforms
// combined, an approximation of the 8580's own tables. Noise combined with another waveform reads
// 0 on either chip: the outputs pull down, and the noise register's bits clear as it clocks until
// a test-bit reset (the model keeps the register whole). No waveform reads 0.
// Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>

struct SidSynth
{
   enum : uint8_t { Gate = 0x01, Sync = 0x02, Ring = 0x04, Test = 0x08 };   // control register bits
   enum : uint8_t { Attack, DecaySustain, Release };
   enum : uint32_t { NoiseReset = 0x7FFFF8 };
   enum Chip : uint8_t { Mos6581, Mos8580 };

   struct Voice
   {
      uint32_t acc;          // the 24-bit phase accumulator
      uint32_t noise;        // the 23-bit noise shift register, clocked as acc's bit 19 rises
      uint16_t freq, pw;     // pw: 12 bits
      uint8_t control, ad, sr;
      uint8_t state, level;
      uint8_t expCount, expPeriod;   // decay and release step once every expPeriod rate steps
      bool holdZero;                 // the level reached 0 and stays until the next gate
      uint16_t rateCount, ratePeriod;   // the 15-bit rate counter, and the count it steps at
      uint32_t envAt;                   // the cycle the envelope is at
   };
   Voice voice[3];
   uint32_t oscAt;    // the cycle the oscillators are at
   uint8_t tracked;   // bit v: voice v's noise register and envelope are kept
   uint8_t noiseHeld; // bit v: voice v's noise register stays where it is while nothing reads it; reset clears it
   Chip chip = Mos6581;   // how combined waveforms read; reset leaves it

   void reset(uint32_t cycle, uint8_t tracked = 7);
   // A write to register reg ($00-$1F) of the chip on `cycle`. Cycles never go back.
   void write(uint8_t reg, uint8_t value, uint32_t cycle);
   // Brings all of it to `cycle`.
   void run(uint32_t cycle);
   // Voice v's waveform output, its top eight bits, as the oscillators are now.
   uint8_t osc(uint8_t v) const;
   uint8_t osc3(uint32_t cycle) { runOscillators(cycle); return osc(2); }
   uint8_t env3(uint32_t cycle) { runEnvelope(voice[2], cycle); return voice[2].level; }
   // Voice v's envelope level at `cycle`; only that voice's envelope runs. The voice must be tracked.
   uint8_t level(uint8_t v, uint32_t cycle) { runEnvelope(voice[v], cycle); return voice[v].level; }
   // The same, leaving the voice where it is. `cycle` must not be before the voice's envAt.
   uint8_t levelAt(uint8_t v, uint32_t cycle) const { Voice x = voice[v]; runEnvelope(x, cycle); return x.level; }
   // The voice whose bit 23 syncs voice v and modulates its triangle.
   static uint8_t source(uint8_t v) { return (uint8_t)(v == 0 ? 2 : v - 1); }
   static uint8_t noiseOut(uint32_t noise);
   // The noise register one clock on.
   static uint32_t clockNoise(uint32_t n) { return ((n << 1) | (((n >> 22) ^ (n >> 17)) & 1)) & 0x7FFFFF; }

private:
   void runOscillators(uint32_t cycle);
   static void runEnvelope(Voice &x, uint32_t cycle);
   static void stepEnvelope(Voice &x);
};
