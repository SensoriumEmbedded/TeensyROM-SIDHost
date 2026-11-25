// SPDX-License-Identifier: MIT
// The SID oscillator and envelope model (host/SidSynth.h): known values, and the lazy model
// against a reference written here that clocks the chip one cycle at a time.
// Build: c++ -std=gnu++17 -O2 -I host tests/synth_test.cpp host/SidSynth.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "SidSynth.h"

// ------------------------------------------------------------------ reference

static const uint16_t Period[16] = {9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251};

struct Ref
{
   SidSynth::Voice v[3];
   uint32_t at;

   void reset(uint32_t cycle)
   {
      for (auto &x : v)
      {
         memset(&x, 0, sizeof x);
         x.noise = 0x7FFFF8;
         x.state = SidSynth::Release;
         x.expPeriod = 1;
         x.holdZero = true;
         x.ratePeriod = Period[0];
      }
      at = cycle;
   }

   void clockEnvelope(SidSynth::Voice &x)
   {
      if (++x.rateCount & 0x8000) x.rateCount = (uint16_t)((x.rateCount + 1) & 0x7FFF);
      if (x.rateCount != x.ratePeriod) return;
      x.rateCount = 0;
      if (x.state != SidSynth::Attack && ++x.expCount != x.expPeriod) return;
      x.expCount = 0;
      if (x.holdZero) return;
      if (x.state == SidSynth::Attack)
      {
         x.level++;
         if (x.level == 0xFF) { x.state = SidSynth::DecaySustain; x.ratePeriod = Period[x.ad & 15]; }
      }
      else if (x.state == SidSynth::DecaySustain) { if (x.level != (x.sr >> 4) * 17) x.level--; }
      else x.level--;
      if (x.level == 0xFF) x.expPeriod = 1;
      else if (x.level == 0x5D) x.expPeriod = 2;
      else if (x.level == 0x36) x.expPeriod = 4;
      else if (x.level == 0x1A) x.expPeriod = 8;
      else if (x.level == 0x0E) x.expPeriod = 16;
      else if (x.level == 0x06) x.expPeriod = 30;
      else if (x.level == 0x00) { x.expPeriod = 1; x.holdZero = true; }
   }

   void clock()
   {
      bool rose[3] = {false, false, false};
      for (int i = 0; i < 3; i++)
      {
         auto &x = v[i];
         if (x.control & 8) continue;
         const uint32_t was = x.acc;
         x.acc = (x.acc + x.freq) & 0xFFFFFF;
         if (!(was & 0x80000) && (x.acc & 0x80000))
            x.noise = ((x.noise << 1) | (((x.noise >> 22) ^ (x.noise >> 17)) & 1)) & 0x7FFFFF;
         rose[i] = !(was & 0x800000) && (x.acc & 0x800000);
      }
      bool synced[3];
      for (int i = 0; i < 3; i++) synced[i] = (v[i].control & 2) && rose[i == 0 ? 2 : i - 1];
      for (int i = 0; i < 3; i++)
         if (synced[i] && !synced[i == 0 ? 2 : i - 1] && !(v[i].control & 8)) v[i].acc = 0;
      for (auto &x : v) clockEnvelope(x);
   }

   void run(uint32_t cycle) { while (at != cycle) { clock(); at++; } }

   void write(uint8_t reg, uint8_t value, uint32_t cycle)
   {
      if (reg >= 0x15) return;
      run(cycle);
      auto &x = v[reg / 7];
      switch (reg % 7)
      {
         case 0: x.freq = (uint16_t)((x.freq & 0xFF00) | value); break;
         case 1: x.freq = (uint16_t)((x.freq & 0xFF) | value << 8); break;
         case 2: x.pw = (uint16_t)((x.pw & 0xF00) | value); break;
         case 3: x.pw = (uint16_t)((x.pw & 0xFF) | (value & 15) << 8); break;
         case 4:
            if ((value & 1) && !(x.control & 1)) { x.state = SidSynth::Attack; x.ratePeriod = Period[x.ad >> 4]; x.holdZero = false; }
            if (!(value & 1) && (x.control & 1)) { x.state = SidSynth::Release; x.ratePeriod = Period[x.sr & 15]; }
            if (value & 8) { x.acc = 0; x.noise = 0x7FFFF8; }
            x.control = value;
            break;
         case 5:
            x.ad = value;
            if (x.state == SidSynth::Attack) x.ratePeriod = Period[value >> 4];
            if (x.state == SidSynth::DecaySustain) x.ratePeriod = Period[value & 15];
            break;
         case 6:
            x.sr = value;
            if (x.state == SidSynth::Release) x.ratePeriod = Period[value & 15];
            break;
      }
   }
};

// Every accumulator, and the noise register and envelope of the voices in `mask`.
static bool same(const SidSynth &s, const Ref &r, unsigned op, uint8_t mask)
{
   for (int i = 0; i < 3; i++)
   {
      const auto &a = s.voice[i], &b = r.v[i];
      const bool kept = mask & (1 << i);
      if (a.acc != b.acc || (kept && (a.noise != b.noise || a.state != b.state || a.level != b.level || a.expCount != b.expCount ||
                                      a.expPeriod != b.expPeriod || a.holdZero != b.holdZero || a.rateCount != b.rateCount ||
                                      a.ratePeriod != b.ratePeriod)))
      {
         fprintf(stderr,
                 "op %u voice %d at %u: acc %06X/%06X noise %06X/%06X state %d/%d level %d/%d exp %d/%d of %d/%d hold %d/%d "
                 "rate %d/%d of %d/%d\n",
                 op, i, r.at, a.acc, b.acc, a.noise, b.noise, a.state, b.state, a.level, b.level, a.expCount, b.expCount,
                 a.expPeriod, b.expPeriod, a.holdZero, b.holdZero, a.rateCount, b.rateCount, a.ratePeriod, b.ratePeriod);
         return false;
      }
   }
   return true;
}

static uint32_t Seed = 0x12345678;
static uint32_t rnd()
{
   Seed ^= Seed << 13;
   Seed ^= Seed >> 17;
   Seed ^= Seed << 5;
   return Seed;
}

// ------------------------------------------------------------------ known values

static void waveforms()
{
   SidSynth s;
   s.reset(0);
   s.write(0x0E, 0x00, 0);
   s.write(0x0F, 0x10, 0);    // voice 3, freq $1000
   s.write(0x12, 0x20, 0);    // saw
   assert(s.osc3(256) == 0x10);   // acc $100000
   s.write(0x12, 0x10, 256);  // triangle: rising half
   assert(s.osc3(256) == 0x20);
   s.run(256 + 2048);           // acc $900000: falling half
   assert(s.osc(2) == (uint8_t)(~0x900000u >> 15));
   s.write(0x10, 0x00, s.oscAt);
   s.write(0x11, 0x08, s.oscAt);   // pulse width $800
   s.write(0x12, 0x40, s.oscAt);
   assert(s.osc(2) == 0xFF);    // acc $900 >= $800
   s.run(s.oscAt + 2048);          // acc $100000 after wrapping
   assert(s.osc(2) == 0x00);
   s.write(0x12, 0x48, s.oscAt);   // test bit: pulse high, accumulator held at 0
   assert(s.osc(2) == 0xFF && s.voice[2].acc == 0);
   s.run(s.oscAt + 5000);
   assert(s.voice[2].acc == 0);
   s.write(0x12, 0x00, s.oscAt);
   assert(s.osc(2) == 0);       // no waveform
   // Saw and triangle together, as tunes test for the chip: never bit 7, as on a 6581.
   s.write(0x12, 0x30, s.oscAt);
   for (int i = 0; i < 4096; i++) assert(s.osc3(s.oscAt + 7) == 0);
   // On an 8580 the AND of the two: bit 7 for the quarter of each period where the saw's top bit
   // and the falling triangle's are both set, and each part alone where the other reads all ones.
   s.chip = SidSynth::Mos8580;
   unsigned high = 0;
   for (int i = 0; i < 4096; i++)
   {
      const uint8_t out = s.osc3(s.oscAt + 7);
      const uint32_t acc = s.voice[2].acc;
      const uint8_t saw = (uint8_t)(acc >> 16), tri = (uint8_t)(((acc & 0x800000) ? ~acc : acc) >> 15);
      assert(out == (saw & tri));
      high += out >> 7;
   }
   assert(high > 4096 / 8 && high < 4096 * 3 / 8);
   s.write(0x12, 0x60, s.oscAt);   // saw and pulse: the saw where the pulse is high, else 0
   s.write(0x10, 0x00, s.oscAt);
   s.write(0x11, 0x08, s.oscAt);   // pulse width half
   for (int i = 0; i < 1024; i++)
   {
      const uint8_t out = s.osc3(s.oscAt + 13);
      const uint32_t acc = s.voice[2].acc;
      assert(out == (((acc >> 12) >= 0x800) ? (uint8_t)(acc >> 16) : 0));
   }
   s.write(0x12, 0xA0, s.oscAt);   // noise and saw: 0 on an 8580 too
   for (int i = 0; i < 256; i++) assert(s.osc3(s.oscAt + 13) == 0);
   s.write(0x12, 0x00, s.oscAt);
   assert(s.osc(2) == 0);   // still none
   s.chip = SidSynth::Mos6581;
}

static void noise()
{
   SidSynth s;
   s.reset(0);
   assert(SidSynth::noiseOut(SidSynth::NoiseReset) == 0xFC);
   s.write(0x0F, 0x10, 0);   // freq $1000: bit 19 rises every 256 cycles, first at 128
   s.write(0x12, 0x80, 0);
   assert(s.osc3(127) == 0xFC);
   uint32_t n = SidSynth::NoiseReset;
   for (int k = 1; k <= 40; k++)
   {
      n = ((n << 1) | (((n >> 22) ^ (n >> 17)) & 1)) & 0x7FFFFF;
      assert(s.voice[2].noise != n);
      s.run(128 + 256 * (k - 1));
      assert(s.voice[2].noise == n && s.osc(2) == SidSynth::noiseOut(n));
   }
   s.write(0x12, 0x88, s.oscAt);   // the test bit resets the register
   assert(s.voice[2].noise == SidSynth::NoiseReset);
}

static void envelopes()
{
   // Attack 0 steps every 9 cycles; the decay from 0xFF to 0 at rate 0 takes 756 rate steps
   // (162 at 1, then 39 at 2, 28 at 4, 12 at 8, 8 at 16, 6 at 30), so it ends 6,804 cycles in.
   SidSynth s;
   s.reset(0);
   s.write(0x13, 0x00, 0);
   s.write(0x14, 0x00, 0);
   s.write(0x12, 0x01, 0);
   assert(s.env3(8) == 0 && s.env3(9) == 1 && s.env3(9 * 100) == 100);
   assert(s.env3(2294) == 0xFE && s.env3(2295) == 0xFF && s.voice[2].state == SidSynth::DecaySustain);
   assert(s.env3(2295 + 6803) == 1 && s.env3(2295 + 6804) == 0 && s.voice[2].holdZero);
   s.run(100000);
   assert(s.voice[2].level == 0);

   // Sustain holds the level; the release from it then steps at the release rate.
   s.reset(0);
   s.write(0x14, 0x80, 0);           // sustain 8: level $88, release 0
   s.write(0x12, 0x01, 0);
   assert(s.env3(50000) == 0x88);
   s.write(0x12, 0x00, 50000);
   assert(s.env3(50000 + 9) == 0x87);

   // The ADSR delay: lowering the period below the count reached runs the counter to 0x7FFF
   // and round from 1 before the next step.
   s.reset(0);
   s.write(0x13, 0xF0, 0);           // attack 15: 31,251 cycles a step
   s.write(0x12, 0x01, 0);
   s.write(0x13, 0x00, 20000);       // attack 0, with the counter at 20,000
   const uint32_t delay = 0x8000 - 20000 + 9 - 1;
   assert(s.env3(20000 + delay - 1) == 0 && s.env3(20000 + delay) == 1);

   // A gate off and on before the first attack step: the release wraps the level to 0xFF.
   s.reset(0);
   s.write(0x12, 0x01, 0);
   s.write(0x12, 0x00, 3);
   assert(s.env3(3 + 9 - 3) == 0xFF);
}

static void syncAndRing()
{
   // Voice 2 at freq $8000 rises through bit 23 every 512 cycles, first at 256. Voice 3 synced
   // to it restarts from 0 there.
   SidSynth s;
   s.reset(0);
   s.write(0x08, 0x80, 0);
   s.write(0x0F, 0x01, 0);           // voice 3, freq $100
   s.write(0x12, 0x22, 0);           // saw, sync
   s.run(255);
   assert(s.voice[2].acc == 255 * 0x100);
   s.run(256);
   assert(s.voice[2].acc == 0);
   s.run(256 + 512);
   assert(s.voice[2].acc == 0);
   s.run(256 + 512 + 10);
   assert(s.voice[2].acc == 10 * 0x100);

   // A source synced on the cycle its own bit 23 rises syncs nothing: voices 1 and 2 both rise
   // at cycle 256, voice 1 resets voice 2, and voice 3, synced to voice 2, runs on.
   SidSynth c;
   c.reset(0);
   c.write(0x01, 0x80, 0);
   c.write(0x08, 0x80, 0);
   c.write(0x0B, 0x02, 0);           // voice 2: sync
   c.write(0x0F, 0x01, 0);
   c.write(0x12, 0x22, 0);           // voice 3: saw, sync
   c.run(256);
   assert(c.voice[1].acc == 0 && c.voice[2].acc == 256 * 0x100);

   // Ring: voice 3's triangle turns over with voice 2's bit 23.
   s.write(0x12, 0x14, s.oscAt);
   const uint32_t a3 = s.voice[2].acc;
   assert(s.voice[1].acc & 0x800000);
   assert(s.osc(2) == (uint8_t)(~a3 >> 15));
}

// Random writes, a quarter of them the value the register holds, and reads at random times.
// With every voice kept, a read brings all of it to now and the whole state must agree; with
// voice 3 alone, as the emulator keeps it, OSC3 and ENV3 must, and every accumulator.
static void againstReference(uint8_t tracked)
{
   SidSynth s;
   Ref r;
   s.reset(1000, tracked);
   r.reset(1000);
   uint8_t regs[0x15] = {};
   uint32_t now = 1000;
   for (unsigned op = 0; op < 40000; op++)
   {
      const uint32_t roll = rnd();
      now += (roll & 7) == 0 ? rnd() % 40000 : rnd() % 700;
      if ((roll >> 3) % 10 < 6)
      {
         const uint8_t reg = (uint8_t)(rnd() % 0x15);
         uint8_t value = (uint8_t)rnd();
         if (reg % 7 == 4 && (rnd() & 7)) value &= (uint8_t)~SidSynth::Test;   // the test bit now and then
         if (reg % 7 == 1 && (rnd() & 3) == 0) value = 0;                       // some stopped oscillators
         if ((rnd() & 3) == 0) value = regs[reg];
         regs[reg] = value;
         s.write(reg, value, now);
         r.write(reg, value, now);
         continue;
      }
      r.run(now);
      if (tracked == 7) s.run(now);
      const uint8_t o3 = s.osc3(now), e3 = s.env3(now);
      if (!same(s, r, op, tracked)) assert(!"lazy model differs from the cycle-by-cycle reference");
      assert(e3 == r.v[2].level);
      // The output from the reference's state, worked out the same way.
      SidSynth view = s;
      for (int i = 0; i < 3; i++) { view.voice[i].acc = r.v[i].acc; view.voice[i].noise = r.v[i].noise; }
      assert(o3 == view.osc(2));
   }
}

int main()
{
   waveforms();
   noise();
   envelopes();
   syncAndRing();
   againstReference(7);
   againstReference(4);
   puts("PASS: SID synth waveforms, noise, envelopes, sync, ring and the lazy model against the cycle-by-cycle reference");
   return 0;
}
