// SPDX-License-Identifier: MIT
// A call's writes one bus cycle at a time (host/SidHold.h), against the loop it replaces, which
// held the CPU from the grant to the release and checked every phi2 falling edge. The bus, the
// PHI2 interrupt and DMAByte are modeled in ARM cycles: an interrupt on each phi2 rising, taken
// late now and then as a thread-mode masked section or a slow fetch would; an access that ends a
// little before the next falling edge (on the bench as little as 21 ARM cycles), past it now and
// then, or at the BA check if BA is low. SidBus.h's call loop is mirrored here: decide on the
// coming edge, return if it carries nothing, wait for it only while phi2 is still high, and after
// an access go on only to a write due on the next edge.
// Build: c++ -std=gnu++17 -I host tests/hold_test.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "SidHold.h"

enum : uint32_t { ArmHz = 816000000, PalHz = 985248, NtscHz = 1022727 };

static uint64_t Rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(uint32_t n) { Rng ^= Rng << 13; Rng ^= Rng >> 7; Rng ^= Rng << 17; return (uint32_t)(Rng % n); }
static double rndf() { return rnd(1u << 24) / (double)(1u << 24); }

struct Setup
{
   uint32_t busHz;
   double ppm;          // the real machine's crystal off its nominal rate
   double entryMax;     // an interrupt's entry after phi2 rising, at most, in bus cycles
   double delayChance;  // an interrupt taken late, by up to 1.5 bus cycles; with it, an access
                        // that runs past the next falling edge as often
   double freeChance;   // a cycle with a read or screen byte to make
};

struct Landing { uint32_t edge; bool late; };

struct Run
{
   std::vector<Landing> landed;       // each write, in order
   std::vector<uint32_t> slips;       // each call's
   std::vector<uint32_t> takenUp;     // each call's due, as the hold took it up
   std::vector<bool> seen;            // edges an interrupt decided on while phi2 was high
   double busy = 0, held = 0;         // ARM cycles the interrupt kept, and the hold lasted
};

struct Bus
{
   double period, f0;   // phi2 falling edge j at f0 + j * period; rising half a period before
   uint32_t base;       // ARM time 0, so the clock wraps during a run
   double refuseArm;
   std::vector<bool> baLow, freeWork;
   std::vector<uint8_t> poll;   // the counts between each falling edge and the poll that sees it
   uint32_t u32(double t) const { return base + (uint32_t)llround(t); }
   uint32_t fell(uint32_t j) const { return u32(edge(j)) + poll[j]; }
   double edge(uint32_t j) const { return f0 + j * period; }
   bool phi2High(double t) const { double p = (t - f0) / period; return p - floor(p) >= 0.5; }
   double lastRise(double t) const { return f0 + (floor((t - f0) / period + 0.5) - 0.5) * period; }
   uint32_t coming(double t) const { return (uint32_t)ceil((t - f0) / period); }
};

struct CallSpec { uint32_t dueEdge; double duePhase; std::vector<BusWrite> writes; };

// The hold, run as SidBus.h runs it. Returns what landed where.
static Run perCycle(const Bus &bus, const SidHoldTiming &tim, const std::vector<CallSpec> &calls, uint32_t grantEdge, const Setup &s)
{
   Run run;
   run.seen.assign(bus.baLow.size(), false);
   size_t ci = 0;
   SidHoldCall call{};
   const auto takeUp = [&](double t)
   {
      const uint32_t now = bus.u32(t), due = bus.u32(bus.edge(calls[ci].dueEdge) + calls[ci].duePhase * bus.period);
      call.writes = calls[ci].writes.data();
      call.count = (uint16_t)calls[ci].writes.size();
      call.due = (int32_t)(due - now) < 0 ? now : due;
      call.next = call.slip = 0;
      call.started = false;
      run.takenUp.push_back(call.due);
   };
   // DMAByte's access ends this far before the next falling edge, or runs past it.
   const auto accessEnd = [&](uint32_t j) { return bus.edge(j + 1) - (rndf() < s.delayChance ? -10.0 - rnd(50) : 20.0 + rnd(90)); };
   double t = bus.edge(grantEdge) + bus.period / 2 + 1 + rndf() * s.entryMax * bus.period;   // the first held rising edge
   const double start = t;
   bool begun = false, done = false;
   while (!done)
   {
      const double entered = t;
      if (!begun) { takeUp(t); begun = true; }
      for (;;)   // callCycles
      {
         if (call.next >= call.count)
         {
            run.slips.push_back(call.slip);
            if (++ci == calls.size()) { done = true; t = bus.edge(bus.coming(t)); break; }   // release at phi2 falling
            takeUp(t);
         }
         const SidHoldStep step = sidHoldPlan(call, bus.u32(t), tim);
         const bool high = bus.phi2High(t);
         uint32_t j = bus.coming(t);
         if (high) run.seen[j] = true;
         if (step == SidHoldNothing || (step == SidHoldFree && !bus.freeWork[j]) || !high) break;
         t = bus.edge(j);
         if (step == SidHoldFree)
         {
            t = bus.baLow[j] ? t + bus.refuseArm : accessEnd(j);
            break;
         }
         bool late = false, again = false;
         if (!sidHoldWriteNow(call, bus.fell(j), tim, late)) break;
         for (;;)
         {
            const bool nextToo = sidHoldNextToo(call);
            if (bus.baLow[j])
            {
               sidHoldWrote(call, false);
               t += bus.refuseArm;
               break;
            }
            run.landed.push_back({j, late});
            t = accessEnd(j) + 4 + rnd(8);   // DMAByte's return, to the phi2 check
            const bool onTime = nextToo && bus.phi2High(t) && bus.coming(t) == j + 1;
            if (onTime)
            {
               run.seen[++j] = true;
               t = bus.edge(j);
            }
            t += 10 + rnd(20);   // the write's bookkeeping
            if (sidHoldWrote(call, true)) { again = true; break; }
            if (!onTime) break;
            late = false;
            if (!sidHoldWriteNow(call, bus.fell(j), tim, late)) break;
         }
         if (!again) break;
      }
      t += 40 + rnd(40);   // the rest of the interrupt and its return
      run.busy += t - entered;
      if (done) break;
      // The next interrupt: at once for a rising edge that came while this one ran, else at the
      // next rising edge plus the entry (the core's wait to nS_RWnReady and the call to the snoop).
      const double rose = bus.lastRise(t);
      double next = rose > entered ? t + 30 + rnd(80) : rose + bus.period + 1 + rndf() * s.entryMax * bus.period;
      if (rndf() < s.delayChance) next += rndf() * 1.5 * bus.period;
      t = next;
   }
   run.held = t - start;
   return run;
}

// The loop it replaces, on the edges the interrupts reached: the call starts on the first such
// edge at or after its due time, and a write goes out on the first such edge its offset and slip
// have come by.
static Run reference(const Bus &bus, const SidHoldTiming &tim, const std::vector<CallSpec> &calls, const Run &model, uint32_t grantEdge)
{
   Run run;
   size_t ci = 0, w = 0;
   uint32_t slip = 0, startedAt = 0;
   bool started = false;
   for (uint32_t j = grantEdge + 1; j < bus.baLow.size() && ci < calls.size(); j++)
   {
      if (!model.seen[j]) continue;
      const uint32_t fell = bus.fell(j), due = model.takenUp[ci];
      bool startedLate = false;
      if (!started)
      {
         if ((int32_t)(fell - due) < 0) continue;
         started = true;
         startedAt = fell;
         startedLate = fell - due > 2 * tim.halfArm + tim.halfArm / 8;
      }
      const uint32_t cycle = sidBusCycles(fell - startedAt, tim.busPerArmQ32);
      const uint32_t want = calls[ci].writes[w].offset + slip;
      if (cycle < want) continue;
      if (bus.baLow[j]) { slip++; continue; }
      run.landed.push_back({j, startedLate || cycle > want});
      if (++w == calls[ci].writes.size())
      {
         run.slips.push_back(slip);
         ci++; w = 0; slip = 0; started = false;
      }
   }
   return run;
}

// Up to n writes as SidCalls.h cuts them: no gap over 64 cycles, no call over 1,000.
static std::vector<BusWrite> makeWrites(uint32_t n)
{
   std::vector<BusWrite> ws;
   uint32_t off = 0;
   for (uint32_t i = 0; i < n && off <= 1000; i++)
   {
      ws.push_back(BusWrite{(uint16_t)off, (uint16_t)(0xD400 + rnd(25)), (uint8_t)rnd(256), 0});
      const uint32_t r = rnd(10);
      off += r == 0 ? 1 : r < 6 ? 4 + rnd(3) : 6 + rnd(59);   // RMW pairs, STA runs, gaps
   }
   return ws;
}

struct Totals { uint32_t runs = 0, writes = 0, late = 0, edgesMissed = 0; double busy = 0, held = 0; };

static void trial(const Setup &s, bool delays, Totals &tot)
{
   Bus bus;
   const double nominal = (double)ArmHz / s.busHz;
   bus.period = nominal / (1 + s.ppm * 1e-6);
   bus.f0 = bus.period * 4 + rndf() * bus.period;
   bus.base = 0xFFFFFFFFu - rnd(1u << 21);
   bus.refuseArm = 200 * (ArmHz / 1e9);
   const SidHoldTiming tim{(uint32_t)(((uint64_t)s.busHz << 32) / ArmHz), (uint32_t)(ArmHz / s.busHz / 2)};
   const uint32_t edges = 16000;
   bus.baLow.assign(edges, false);
   bus.freeWork.assign(edges, false);
   bus.poll.assign(edges, 0);
   for (uint32_t j = 0; j < edges; j++) { bus.freeWork[j] = rndf() < s.freeChance; bus.poll[j] = (uint8_t)rnd(4); }
   for (uint32_t k = 0; k < 6; k++)   // badline windows, and a sprite's few cycles
   {
      const uint32_t at = 20 + rnd(edges - 100), len = rnd(2) ? 40 + rnd(4) : 2 + rnd(4);
      for (uint32_t j = at; j < at + len; j++) bus.baLow[j] = true;
   }
   const uint32_t grantEdge = 10 + rnd(20);
   std::vector<CallSpec> calls;
   uint32_t at = grantEdge + 3 + rnd(25);   // the first call's lead left after the grant
   const uint32_t n = 1 + rnd(3);
   for (uint32_t i = 0; i < n; i++)
   {
      CallSpec c{at, rndf(), makeWrites(1 + rnd(40))};
      if (i == 0 && rnd(8) == 0) c.dueEdge = grantEdge - rnd(3);   // due before the hold came: a late call
      at += c.writes.back().offset + 1 + rnd(60);   // chained, due soon after, or already due
      calls.push_back(c);
   }
   Setup run = s;
   if (!delays) run.delayChance = 0;
   const Run model = perCycle(bus, tim, calls, grantEdge, run);
   const Run ref = reference(bus, tim, calls, model, grantEdge);
   size_t written = 0;
   for (const CallSpec &c : calls) written += c.writes.size();
   assert(model.landed.size() == written);
   assert(ref.landed.size() == written);
   assert(model.slips == ref.slips);
   for (size_t i = 0; i < written; i++)
   {
      if (model.landed[i].edge != ref.landed[i].edge || model.landed[i].late != ref.landed[i].late)
      {
         fprintf(stderr, "FAIL: write %zu lands on edge %u%s, the loop's on %u%s\n", i, model.landed[i].edge,
                 model.landed[i].late ? " late" : "", ref.landed[i].edge, ref.landed[i].late ? " late" : "");
         assert(false);
      }
      tot.late += model.landed[i].late;
   }
   // Without delays every write's edge was reached, though the edges after free accesses were not.
   if (!delays)
      for (const Landing &l : model.landed)
         if (l.late) { fprintf(stderr, "FAIL: a write lands late on edge %u with no delay\n", l.edge); assert(false); }
   for (uint32_t j = grantEdge + 1; j <= model.landed.back().edge; j++) tot.edgesMissed += !model.seen[j];
   tot.runs++;
   tot.writes += (uint32_t)written;
   tot.busy += model.busy;
   tot.held += model.held;
}

int main()
{
   const Setup setups[] = {
      {PalHz, 0, 0.45, 0.03, 0.05}, {NtscHz, 0, 0.45, 0.03, 0.05},
      {PalHz, 300, 0.2, 0.03, 0.3}, {NtscHz, -300, 0.2, 0.03, 0.3},
      {PalHz, -150, 0.49, 0.1, 0}, {NtscHz, 150, 0.0, 0.1, 0.6},
   };
   for (const Setup &s : setups)
   {
      Totals in, late;
      for (int i = 0; i < 3000; i++) trial(s, false, in);
      for (int i = 0; i < 3000; i++) trial(s, true, late);
      assert(in.late == 0);
      assert(late.late > 0);   // the delays did reach the writes
      printf("%s %+.0f ppm: %u writes in time, %u edges passed over, held cycles kept %.0f %% of the time; with delays %u writes late\n",
             s.busHz == PalHz ? "PAL" : "NTSC", s.ppm, in.writes, in.edgesMissed, 100 * in.busy / in.held, late.late);
   }
   printf("PASS: hold\n");
   return 0;
}
