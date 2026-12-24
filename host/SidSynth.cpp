// SPDX-License-Identifier: MIT
// See SidSynth.h.
#include "SidSynth.h"
// Thread mode: on the Teensy it runs from flash, not ITCM, and the table stays out of RAM1.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

// The rate counter's count at which the envelope steps, for each of the 16 rates. 2 ms for
// rate 0's attack is 255 steps of about 7.8 cycles; the chip's counter makes it 9.
static const uint16_t RatePeriod[16] PROGMEM = {9,   32,   63,   95,   149,  220,   267,   313,
                                                392, 977, 1954, 3126, 3907, 11720, 19532, 31251};

FLASHMEM void SidSynth::reset(uint32_t cycle, uint8_t trackedVoices)
{
   for (Voice &x : voice)
   {
      x = Voice{};
      x.noise = NoiseReset;
      x.state = Release;
      x.expPeriod = 1;
      x.holdZero = true;
      x.ratePeriod = RatePeriod[0];
      x.envAt = cycle;
   }
   oscAt = cycle;
   tracked = trackedVoices;
   noiseHeld = 0;
}

// Tunes write most registers again with the value they hold, and change waveforms far more
// often than anything that moves the state: those writes run nothing.
FLASHMEM void SidSynth::write(uint8_t reg, uint8_t value, uint32_t cycle)
{
   if (reg >= 0x15) return;   // the filter and volume change neither oscillators nor envelopes
   const uint8_t v = reg / 7;
   Voice &x = voice[v];
   const bool envelope = tracked & (1 << v);
   switch (reg % 7)
   {
      case 0:
         if ((uint8_t)x.freq == value) break;
         runOscillators(cycle);
         x.freq = (uint16_t)((x.freq & 0xFF00) | value);
         break;
      case 1:
         if (x.freq >> 8 == value) break;
         runOscillators(cycle);
         x.freq = (uint16_t)((x.freq & 0x00FF) | (value << 8));
         break;
      case 2: x.pw = (uint16_t)((x.pw & 0x0F00) | value); break;   // the output only
      case 3: x.pw = (uint16_t)((x.pw & 0x00FF) | ((value & 0x0F) << 8)); break;
      case 4:
         if ((x.control ^ value) & (Sync | Test)) runOscillators(cycle);   // ring changes the output only
         if (envelope && ((x.control ^ value) & Gate)) runEnvelope(x, cycle);
         if ((value & Gate) && !(x.control & Gate))
         {
            x.state = Attack;
            x.ratePeriod = RatePeriod[x.ad >> 4];
            x.holdZero = false;
         }
         else if (!(value & Gate) && (x.control & Gate))
         {
            x.state = Release;
            x.ratePeriod = RatePeriod[x.sr & 0x0F];
         }
         if (value & Test)
         {
            x.acc = 0;
            x.noise = NoiseReset;
         }
         x.control = value;
         break;
      case 5:
         if (x.ad == value) break;
         if (envelope) runEnvelope(x, cycle);
         x.ad = value;
         if (x.state == Attack) x.ratePeriod = RatePeriod[x.ad >> 4];
         else if (x.state == DecaySustain) x.ratePeriod = RatePeriod[x.ad & 0x0F];
         break;
      case 6:
         if (x.sr == value) break;
         if (envelope) runEnvelope(x, cycle);
         x.sr = value;
         if (x.state == Release) x.ratePeriod = RatePeriod[x.sr & 0x0F];
         break;
   }
}

FLASHMEM void SidSynth::run(uint32_t cycle)
{
   runOscillators(cycle);
   for (uint8_t v = 0; v < 3; v++)
      if (tracked & (1 << v)) runEnvelope(voice[v], cycle);
}

// ------------------------------------------------------------------ oscillators

FLASHMEM uint8_t SidSynth::noiseOut(uint32_t n)
{
   return (uint8_t)(((n >> 13) & 0x80) | ((n >> 12) & 0x40) | ((n >> 9) & 0x20) | ((n >> 7) & 0x10) |
                    ((n >> 6) & 0x08) | ((n >> 3) & 0x04) | ((n >> 1) & 0x02) | (n & 0x01));
}

FLASHMEM uint8_t SidSynth::osc(uint8_t v) const
{
   const Voice &x = voice[v];
   const uint8_t waves = x.control >> 4;
   if (waves == 8) return noiseOut(x.noise);
   const bool combined = waves & (waves - 1);
   if (!waves || (combined && (chip == Mos6581 || (waves & 8)))) return 0;
   uint8_t out = 0xFF;
   if (waves & 1)
   {
      const uint32_t msb = (x.control & Ring) ? x.acc ^ voice[source(v)].acc : x.acc;
      out &= (uint8_t)(((msb & 0x800000) ? ~x.acc : x.acc) >> 15);
   }
   if (waves & 2) out &= (uint8_t)(x.acc >> 16);
   if (waves & 4) out &= ((x.control & Test) || (x.acc >> 12) >= x.pw) ? 0xFF : 0x00;
   return out;
}

// Cycles from accumulator `acc` stepping by `freq` until its bit 23 next rises. freq is at most
// 16 bits, so bit 23 cannot be stepped over.
static uint32_t toMsbRise(uint32_t acc, uint32_t freq)
{
   const uint32_t target = acc < 0x800000 ? 0x800000 : 0x1800000;
   return (target - acc + freq - 1) / freq;
}

FLASHMEM void SidSynth::runOscillators(uint32_t cycle)
{
   uint32_t cycles = cycle - oscAt;
   if ((int32_t)cycles <= 0) return;
   oscAt = cycle;
   while (cycles)
   {
      // Run to the next sync, or to the end. A source in test, or stopped, never rises.
      uint32_t span = cycles;
      bool rises[3] = {false, false, false};
      for (uint8_t v = 0; v < 3; v++)
      {
         const Voice &s = voice[source(v)];
         if (!(voice[v].control & Sync) || (s.control & Test) || !s.freq) continue;
         const uint32_t t = toMsbRise(s.acc, s.freq);
         if (t < span) { span = t; rises[0] = rises[1] = rises[2] = false; }
         if (t == span) rises[source(v)] = true;
      }
      for (uint8_t v = 0; v < 3; v++)
      {
         Voice &x = voice[v];
         if (x.control & Test) continue;
         const uint64_t end = (uint64_t)x.acc + (uint64_t)span * x.freq;
         if (tracked & ~noiseHeld & (1 << v))
            for (uint64_t clocks = ((end + 0x80000) >> 20) - ((x.acc + 0x80000) >> 20); clocks; clocks--)
               x.noise = clockNoise(x.noise);
         x.acc = (uint32_t)end & 0xFFFFFF;
      }
      // A source that is being synced itself on the same cycle syncs nothing.
      bool synced[3];
      for (uint8_t v = 0; v < 3; v++) synced[v] = (voice[v].control & Sync) && rises[source(v)];
      for (uint8_t v = 0; v < 3; v++)
         if (synced[v] && !synced[source(v)] && !(voice[v].control & Test)) voice[v].acc = 0;
      cycles -= span;
   }
}

// ------------------------------------------------------------------ envelopes

FLASHMEM void SidSynth::stepEnvelope(Voice &x)
{
   if (x.state != Attack && ++x.expCount != x.expPeriod) return;
   x.expCount = 0;
   if (x.holdZero) return;
   switch (x.state)
   {
      case Attack:
         // From 0xFF (a gate off and on again at the top), the level wraps to 0 and holds there.
         x.level++;
         if (x.level == 0xFF)
         {
            x.state = DecaySustain;
            x.ratePeriod = RatePeriod[x.ad & 0x0F];
         }
         break;
      case DecaySustain:
         if (x.level != (x.sr >> 4) * 0x11) x.level--;
         break;
      default:
         x.level--;
         break;
   }
   switch (x.level)
   {
      case 0xFF: x.expPeriod = 1; break;
      case 0x5D: x.expPeriod = 2; break;
      case 0x36: x.expPeriod = 4; break;
      case 0x1A: x.expPeriod = 8; break;
      case 0x0E: x.expPeriod = 16; break;
      case 0x06: x.expPeriod = 30; break;
      case 0x00: x.expPeriod = 1; x.holdZero = true; break;
   }
}

// Whole rate steps from a step just taken (the rate counter at 0) that change nothing but the
// counters and the level: up to the step before the next level where something changes (a new
// exponential period, the top of the attack, the sustain level, zero). Returns how many it took
// of `steps`; the steps it leaves, stepEnvelope takes one at a time.
// The levels at which the exponential period changes, other than 0 and 0xFF.
static const uint8_t ExpLevelsUp[] PROGMEM = {0x06, 0x0E, 0x1A, 0x36, 0x5D};
static const uint8_t ExpLevelsDown[] PROGMEM = {0x5D, 0x36, 0x1A, 0x0E, 0x06};

static FLASHMEM uint32_t quietSteps(SidSynth::Voice &x, uint32_t steps)
{
   if (x.state == SidSynth::Attack)
   {
      if (x.level == 0xFF) return 0;   // the next step wraps to 0 and holds there
      uint8_t next = 0xFF;
      for (const uint8_t at : ExpLevelsUp)
         if (at > x.level) { next = at; break; }
      const uint32_t room = (uint32_t)(next - x.level - 1), n = steps < room ? steps : room;
      x.level = (uint8_t)(x.level + n);
      return n;
   }
   if (!x.level || x.expCount >= x.expPeriod) return 0;   // from 0 the next decrement wraps to 0xFF
   uint8_t floor = 0;
   for (const uint8_t at : ExpLevelsDown)
      if (at < x.level) { floor = at; break; }
   const uint8_t sustain = (uint8_t)((x.sr >> 4) * 0x11);
   if (x.state == SidSynth::DecaySustain && sustain < x.level && sustain > floor) floor = sustain;
   const uint32_t period = x.expPeriod, toFirst = period - x.expCount;   // steps to the next decrement
   const uint32_t room = (uint32_t)(x.level - floor - 1);                // decrements before the one that reaches floor
   if (steps < toFirst || !room)
   {
      const uint32_t n = steps < toFirst - 1 ? steps : toFirst - 1;
      x.expCount = (uint8_t)(x.expCount + n);
      return n;
   }
   const uint32_t most = 1 + (steps - toFirst) / period, down = most < room ? most : room;
   const uint32_t taken = toFirst + (down - 1) * period;
   const uint32_t rest = steps - taken, extra = rest < period - 1 ? rest : period - 1;
   x.level = (uint8_t)(x.level - down);
   x.expCount = (uint8_t)extra;
   return taken + extra;
}

FLASHMEM void SidSynth::runEnvelope(Voice &x, uint32_t cycle)
{
   uint32_t cycles = cycle - x.envAt;
   if ((int32_t)cycles <= 0) return;
   x.envAt = cycle;
   while (cycles)
   {
      // The rate counter steps the envelope when it reaches the period. Set below the count
      // already reached, it runs on to 0x7FFF and wraps to 1 first: the ADSR delay.
      const uint32_t count = x.rateCount, period = x.ratePeriod;
      const uint32_t toWrap = 0x8000 - count;
      const uint32_t toStep = count < period ? period - count : toWrap + period - 1;
      if (cycles < toStep)
      {
         x.rateCount = (uint16_t)(count < period || cycles < toWrap ? count + cycles : 1 + (cycles - toWrap));
         return;
      }
      cycles -= toStep;
      x.rateCount = 0;
      stepEnvelope(x);
      // At a level nothing moves until the next write, only the counters run: skip the steps.
      // The step can have changed the period (the attack's last step starts the decay).
      const bool held = x.holdZero || (x.state == DecaySustain && x.level == (x.sr >> 4) * 0x11);
      if (held && cycles >= x.ratePeriod)
      {
         // The period only changes on a step that has just zeroed the count, so the count is
         // always below it.
         const uint32_t steps = cycles / x.ratePeriod;
         x.expCount = x.state == Attack ? 0 : (uint8_t)((x.expCount + steps) % x.expPeriod);
         x.rateCount = (uint16_t)(cycles % x.ratePeriod);
         return;
      }
      if (cycles >= x.ratePeriod) cycles -= quietSteps(x, cycles / x.ratePeriod) * x.ratePeriod;
   }
}
