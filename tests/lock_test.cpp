// SPDX-License-Identifier: MIT
// The phase lock (host/SidLock.h) against a modeled real machine whose crystal is off the
// standard's clock, on an ARM cycle counter that wraps during the run. Thread mode's use of it
// (LockFrame in SIDHost.ino) and the player's edge watch (SidBus.h) are Arduino code, so they are
// modeled here: an edge is the first bus cycle of a line, read with a few ARM cycles of jitter, and
// a call starts on the first bus cycle at or after its due time, as the player's call loop does.
// Build: c++ -std=gnu++17 -I host tests/lock_test.cpp host/SidLock.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>
#include "SidLock.h"

enum : uint32_t { ArmHz = 816000000, PalHz = 985248, NtscHz = 1022727, Slew = 65, EdgeEvery = 4 };

struct Machine
{
   uint16_t cpl, lpf;
   double armPerCycle;   // the real machine's bus cycle, in ARM cycles
   int64_t origin;       // the ARM time, unwrapped, of a bus cycle at line 0's first cycle
   uint32_t cpf() const { return (uint32_t)cpl * lpf; }
   double at(int64_t cycle) const { return (double)origin + (double)cycle * armPerCycle; }
   // The bus cycle whose phi2 falling is the first at or after ARM time t.
   int64_t cycleAt(double t) const { return (int64_t)ceil((t - (double)origin) / armPerCycle); }
};

static uint32_t Seed = 12345;
static int32_t jitter(int32_t span)
{
   Seed = Seed * 1103515245u + 12345u;
   return (int32_t)((Seed >> 16) % (uint32_t)(2 * span + 1)) - span;
}

// The player's edge, found in a hold that starts near ARM time t: the hold's raster read on the
// cycle there, then the first line after it whose low byte is not 0.
static bool feedEdge(SidLock &lock, const Machine &m, double t)
{
   const int64_t sample = m.cycleAt(t);
   int64_t line = sample / m.cpl + 1;
   if ((uint8_t)(line % m.lpf) == 0) line++;
   const uint32_t sampleArm = (uint32_t)(int64_t)(m.at(sample) + 0.45 * m.armPerCycle);   // DMAByte's re-latch
   const uint32_t edgeArm = (uint32_t)(int64_t)llround(m.at(line * m.cpl)) + (uint32_t)jitter(8);
   return lock.edge(edgeArm, (uint8_t)(line % m.lpf), (uint16_t)((sample / m.cpl) % m.lpf), sampleArm);
}

// The real cycle a call due `c` cycles into a frame based at baseQ16 starts on, as the player
// times it: from the integer base, at the rate the lock gave it.
static int64_t callCycle(const Machine &m, uint64_t baseQ16, int64_t unwrap, uint32_t rateQ16, uint32_t c)
{
   const uint32_t due = (uint32_t)(baseQ16 >> 16) + (uint32_t)(((uint64_t)c * rateQ16) >> 16);
   return m.cycleAt((double)(unwrap + (int64_t)(int32_t)(due - (uint32_t)unwrap)));
}

struct Result { uint32_t relocks = 0, lockedFrames = 0, exactFrames = 0; int32_t worst = 0; };

// Frames queued one after another, each aligned as LockFrame does, with an edge every EdgeEvery
// frames from a hold a frame before the next base. jumpAt: a frame whose base an underrun moved on
// by jumpCycles first; pauseAt: one a pause of pauseMs moved on, past the last edge's reach, which
// is not aligned until the next edge; quietAt: the first of quietMs of frames with no edge, as a
// tune whose calls leave the holds no room, unaligned once the last edge is out of reach. Exact
// once the line length is measured: the first call, one mid-frame and the last cycle start on the
// real cycle the emulated beam was on.
static Result run(uint16_t cpl, uint16_t lpf, uint32_t clockHz, double ppm, uint32_t framePos, uint32_t frames,
                  uint32_t jumpAt = UINT32_MAX, uint32_t jumpCycles = 0, uint32_t pauseAt = UINT32_MAX, uint32_t pauseMs = 0,
                  uint32_t quietAt = UINT32_MAX, uint32_t quietMs = 0)
{
   Machine m{cpl, lpf, (double)ArmHz / (clockHz * (1.0 + ppm * 1e-6)), (int64_t)UINT32_MAX - 300000000, };
   SidLock lock;
   lock.reset(ArmHz, clockHz, cpl, lpf);
   int64_t clock = m.origin + 52345678;   // unwrapped ARM time of the planned base, past the origin
   uint64_t plannedQ16 = (uint64_t)(uint32_t)clock << 16;
   Result r;
   const uint32_t measuredAfter = (uint32_t)((double)SidLock::MinSpanMs / 1000 * clockHz / m.cpf()) + 2 * EdgeEvery;
   const uint32_t quietEnd = quietAt == UINT32_MAX ? quietAt : quietAt + (uint32_t)((uint64_t)quietMs * clockHz / 1000 / m.cpf());
   for (uint32_t f = 0; f < frames; f++)
   {
      const bool quiet = f >= quietAt && f < quietEnd;
      lock.expire((uint32_t)(plannedQ16 >> 16));
      if (f == jumpAt)
      {
         plannedQ16 += (uint64_t)jumpCycles * lock.armPerCycleQ16();
         clock += (int64_t)(((uint64_t)jumpCycles * lock.armPerCycleQ16()) >> 16);
      }
      if (f == pauseAt)
      {
         plannedQ16 += (uint64_t)((uint64_t)ArmHz / 1000 * pauseMs) << 16;
         clock += (int64_t)ArmHz / 1000 * pauseMs;
         lock.forget();
         assert(feedEdge(lock, m, (double)clock - m.cpf() * m.armPerCycle));
      }
      if (f % EdgeEvery == 0 && !quiet) assert(feedEdge(lock, m, (double)clock - m.cpf() * m.armPerCycle));
      const uint32_t rate = lock.armPerCycleQ16();
      if (!lock.near((uint32_t)(plannedQ16 >> 16)))
      {
         assert(quiet);
         plannedQ16 += (uint64_t)m.cpf() * rate;
         clock += (int64_t)(((uint64_t)m.cpf() * rate) >> 16);
         continue;
      }
      const uint64_t aligned = lock.align(plannedQ16, framePos, Slew);
      const int64_t moved = (int64_t)(aligned - plannedQ16);
      if (moved > (int64_t)Slew * rate) r.relocks++;
      assert(moved > -(int64_t)Slew * rate - 65536);
      assert(moved < (int64_t)m.cpf() * rate);
      clock += moved / 65536;
      r.lockedFrames++;
      bool exact = true;
      for (uint32_t c : {0u, 5000u, m.cpf() - 1})
      {
         const int64_t real = callCycle(m, aligned, clock, rate, c);
         int32_t off = (int32_t)(((real % m.cpf()) + m.cpf() - (framePos + c) % m.cpf()) % m.cpf());
         if (off > (int32_t)m.cpf() / 2) off -= (int32_t)m.cpf();
         if (off) exact = false;
         if (f >= measuredAfter && f != jumpAt && f != pauseAt && abs(off) > abs(r.worst)) r.worst = off;
      }
      if (exact) r.exactFrames++;
      plannedQ16 = aligned + (uint64_t)m.cpf() * rate;
      clock += (int64_t)(((uint64_t)m.cpf() * rate) >> 16);
   }
   return r;
}

int main()
{
   // Line resolution: the edge's low byte picks the line after the sample, or the one after that.
   {
      SidLock lock;
      lock.reset(ArmHz, PalHz, 63, 312);
      const uint32_t line = (uint32_t)(((uint64_t)ArmHz * 63) / PalHz);
      assert(lock.edge(1000 + line / 3, 101, 100, 1000) && lock.edgeLine == 101);
      assert(lock.edge(5000 + line + line / 2, 102, 100, 5000) && lock.edgeLine == 102);
      assert(lock.edge(9000 + line + line / 2, 1, 311, 9000) && lock.edgeLine == 1);     // past line 0, left out
      assert(lock.edge(9000 + line + line / 2, 1, 255, 9000) && lock.edgeLine == 257);   // past line 256, which reads 0
      assert(!lock.edge(9000 + line / 2, 105, 100, 9000) && lock.edgeLine == 257 && lock.rejected == 1);
      assert(!lock.edge(9000, 101, 100, 9000 + line) && lock.rejected == 2);      // an edge before its sample
   }

   // Locked on PAL and NTSC, with the machine's crystal on either side of the clock: once the line
   // length is measured, every call starts on the real cycle the emulated beam was on, and only the
   // first frame moves further than a line.
   const struct { uint16_t cpl, lpf; uint32_t hz; } standards[] = {{63, 312, PalHz}, {65, 263, NtscHz}};
   for (const auto &s : standards)
      for (double ppm : {-130.0, -30.0, 0.0, 45.0, 130.0})
         for (uint32_t pos : {0u, 7777u, (uint32_t)s.cpl * s.lpf - 1})
         {
            const Result r = run(s.cpl, s.lpf, s.hz, ppm, pos, 250);
            if (r.worst || r.relocks != 1)
               fprintf(stderr, "FAIL %u lines %+.0f ppm pos %u: worst %d cycles, relocks %u\n", s.lpf, ppm, pos, r.worst, r.relocks);
            assert(r.worst == 0);
            assert(r.relocks == 1);
         }

   // An underrun moves a base on by most of a frame: the lock starts again on the next real
   // frame there, later, and is exact again at once.
   {
      const Result r = run(63, 312, PalHz, 80.0, 4321, 200, 120, 11111);
      assert(r.relocks == 2 && r.worst == 0);
   }

   // A pause of three seconds leaves the last edge out of reach: the next one restarts the lock,
   // with the line length measured before the pause, and it is exact at once.
   {
      const Result r = run(65, 263, NtscHz, -60.0, 1234, 200, UINT32_MAX, 0, 101, 3000);
      assert(r.relocks == 2 && r.worst == 0);
   }

   // Six seconds with no edge, longer than the ARM counter takes to come round: the last edge is
   // dropped, not read as a new one, and the frames keep their place on the measured clock.
   {
      const Result r = run(63, 312, PalHz, -37.0, 4321, 600, UINT32_MAX, 0, UINT32_MAX, 0, 100, 6000);
      assert(r.relocks == 1 && r.worst == 0);
   }

   // A line length past MaxPpm is not taken: the estimate stays at the standard's.
   {
      SidLock lock;
      lock.reset(ArmHz, PalHz, 63, 312);
      const uint32_t nominal = lock.armPerLineQ16;
      Machine m{63, 312, (double)ArmHz / (PalHz * (1.0 + 900e-6)), 1000000};
      for (uint32_t i = 0; i < 12; i++) feedEdge(lock, m, 1000000 + i * 0.1 * ArmHz);
      assert(lock.armPerLineQ16 == nominal && lock.rejected > 0);
   }

   printf("PASS: lock\n");
   return 0;
}
