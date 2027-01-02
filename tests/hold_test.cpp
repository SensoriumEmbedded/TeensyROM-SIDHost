// SPDX-License-Identifier: MIT
// A call's writes one bus cycle at a time (host/SidHold.h), against the loop it replaces, which
// held the CPU from the grant to the release and checked every phi2 falling edge. The bus, the
// PHI2 interrupt and DMAByte are modeled in ARM cycles: an interrupt on each phi2 rising, taken
// late now and then as a thread-mode masked section or a slow fetch would; an access that ends a
// little before the next falling edge (on the bench as little as 21 ARM cycles), past it now and
// then, or at the BA check if BA is low. SidBus.h's call loop is mirrored here: decide on the
// coming edge, return if it carries nothing, wait for it only while phi2 is still high, and after
// an access go on only to a write due on the next edge.
// The reference puts each write on the later of two cycles: its own time, or the write before it
// plus the tune's gap, cut to SidHoldMinGap if it is longer.
// Build: c++ -std=gnu++17 -I host tests/hold_test.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include <algorithm>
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
   std::vector<uint32_t> waits;       // each call's cycles waited for BA
   std::vector<uint32_t> dues;        // each call's own time, and when the hold took it up
   std::vector<uint32_t> takenUp;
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

static uint32_t later(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0 ? b : a; }
// From the last write of the call before to this call's first, in ARM cycles of the tune's own time.
static int32_t tuneGap(const CallSpec &before, uint32_t dueBefore, uint32_t due, const SidHoldTiming &tim)
{
   return (int32_t)(due - dueBefore - (uint32_t)llround(before.writes.back().offset * 4294967296.0 / tim.busPerArmQ32));
}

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
      const uint32_t soonest = ci ? later(now, sidHoldAfter(call, tuneGap(calls[ci - 1], call.due, due, tim), tim)) : now;
      sidHoldTakeUp(call, calls[ci].writes.data(), (uint16_t)calls[ci].writes.size(), due, soonest);
      run.dues.push_back(due);
      run.takenUp.push_back(now);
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
            run.waits.push_back(call.waits);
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
// edge it may, and a write goes out on the first such edge its cycle has come by. Edges are
// counted, not worked out from the clock.
static Run reference(const Bus &bus, const SidHoldTiming &tim, const std::vector<CallSpec> &calls, const Run &model, uint32_t grantEdge)
{
   Run run;
   size_t ci = 0, w = 0;
   uint32_t waits = 0, startEdge = 0, behind = 0, want = 0, last = 0;
   bool started = false;
   const int32_t h = (int32_t)tim.halfArm, poll = h / 8;
   for (uint32_t j = grantEdge + 1; j < bus.baLow.size() && ci < calls.size(); j++)
   {
      if (!model.seen[j]) continue;
      const uint32_t fell = bus.fell(j), due = model.dues[ci];
      const std::vector<BusWrite> &ws = calls[ci].writes;
      bool startedLate = false;
      if (!started)
      {
         uint32_t from = later(due, model.takenUp[ci]);
         if (ci)
         {
            const int32_t gap = tuneGap(calls[ci - 1], model.dues[ci - 1], due, tim);
            from = later(from, bus.fell(last) + (uint32_t)((gap < 16 * h ? gap : 16 * h) - h));
         }
         if ((int32_t)(fell - from) < 0) continue;
         started = true;
         startEdge = j;
         behind = (uint32_t)fmax(0, floor(((double)(fell - due) - h - poll) * tim.busPerArmQ32 / 4294967296.0 + 0.5));
         want = behind + ws[0].offset;
         startedLate = (int32_t)(fell - from) > 2 * h + poll;
      }
      const uint32_t cycle = behind + (j - startEdge);
      if (cycle < want) continue;
      if (bus.baLow[j]) { want++; waits++; continue; }
      run.landed.push_back({j, startedLate || cycle > want});
      last = j;
      if (++w == ws.size())
      {
         run.waits.push_back(waits);
         ci++; w = 0; waits = 0; started = false;
         continue;
      }
      const uint32_t gap = ws[w].offset - ws[w - 1].offset;
      want = std::max<uint32_t>(ws[w].offset, want + std::min<uint32_t>(gap, 8));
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

struct Totals { uint32_t runs = 0, writes = 0, late = 0, edgesMissed = 0, behind = 0, caughtUp = 0; double busy = 0, held = 0; };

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
      const uint32_t at = 20 + rnd(rnd(2) ? 2000 : edges - 100), len = rnd(2) ? 40 + rnd(4) : 2 + rnd(4);
      for (uint32_t j = at; j < at + len; j++) bus.baLow[j] = true;
   }
   const uint32_t grantEdge = 10 + rnd(20);
   std::vector<CallSpec> calls;
   uint32_t at = grantEdge + 3 + rnd(25);   // the first call's lead left after the grant
   const uint32_t n = 1 + rnd(3);
   for (uint32_t i = 0; i < n; i++)
   {
      CallSpec c{at, rndf(), makeWrites(1 + rnd(40))};
      if (i == 0 && rnd(8) == 0) c.dueEdge = grantEdge - rnd(10);   // due before the hold came: a late call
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
   assert(model.waits == ref.waits);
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
   // And the spacing, from the landings alone: no write before its own time, no gap shorter than the
   // tune's or SidHoldMinGap, a gap up to that as the tune has it unless BA held the write.
   if (!delays)
   {
      size_t i = 0;
      for (size_t ci = 0; ci < calls.size(); ci++)
      {
         bool wasBehind = false;
         for (size_t w = 0; w < calls[ci].writes.size(); w++, i++)
         {
            const uint32_t edge = model.landed[i].edge;
            const double own = calls[ci].dueEdge + calls[ci].duePhase + calls[ci].writes[w].offset, off = edge - own;
            assert(off > -0.5);
            if (off > 1.5) { tot.behind++; wasBehind = true; }
            else if (wasBehind) { tot.caughtUp++; wasBehind = false; }
            if (!i) continue;
            const uint32_t apart = edge - model.landed[i - 1].edge;
            if (!w)
            {
               const double gap = own - (calls[ci - 1].dueEdge + calls[ci - 1].duePhase + calls[ci - 1].writes.back().offset);
               assert(apart + 1 > fmin(gap, 8));
               continue;
            }
            const uint32_t gap = calls[ci].writes[w].offset - calls[ci].writes[w - 1].offset;
            assert(apart >= std::min<uint32_t>(gap, 8));
            if (gap <= 8 && !bus.baLow[edge - apart + gap]) assert(apart == gap);
         }
      }
   }
   for (uint32_t j = grantEdge + 1; j <= model.landed.back().edge; j++) tot.edgesMissed += !model.seen[j];
   tot.runs++;
   tot.writes += (uint32_t)written;
   tot.busy += model.busy;
   tot.held += model.held;
}

// Calls of writes at `offsets`, the first due on edge 100, with BA low on [from, to) edges after it:
// the edges the writes land on, counted from there. The hold is granted at `grant`.
struct Fixed { int due; std::vector<uint16_t> offsets; };
static std::vector<int> landings(const std::vector<Fixed> &in, const std::vector<std::pair<int, int>> &ba, int grant = -10)
{
   Bus bus;
   bus.period = (double)ArmHz / PalHz;
   bus.f0 = bus.period * 4;
   bus.base = 0xFFFFFFFFu - 200000;
   bus.refuseArm = 200 * (ArmHz / 1e9);
   bus.baLow.assign(2000, false);
   bus.freeWork.assign(2000, false);
   bus.poll.assign(2000, 1);
   for (const auto &b : ba) for (int j = b.first; j < b.second; j++) bus.baLow[100 + j] = true;
   std::vector<CallSpec> calls;
   for (const Fixed &f : in)
   {
      calls.push_back(CallSpec{(uint32_t)(99 + f.due), 0.5, {}});
      for (uint16_t o : f.offsets) calls.back().writes.push_back(BusWrite{o, 0xD400, 0, 0});
   }
   const SidHoldTiming tim{(uint32_t)(((uint64_t)PalHz << 32) / ArmHz), ArmHz / PalHz / 2};
   std::vector<int> at;
   for (const Landing &l : perCycle(bus, tim, calls, (uint32_t)(100 + grant), Setup{PalHz, 0, 0.3, 0, 0}).landed) at.push_back((int)l.edge - 100);
   return at;
}

static void expect(const char *what, const std::vector<int> &got, const std::vector<int> &want)
{
   if (got == want) return;
   fprintf(stderr, "FAIL: %s:", what);
   for (int g : got) fprintf(stderr, " %d", g);
   fprintf(stderr, ", want");
   for (int g : want) fprintf(stderr, " %d", g);
   fprintf(stderr, "\n");
   assert(false);
}

static void cases()
{
   using V = std::vector<int>;
   expect("in time", landings({{0, {0, 4, 12, 21, 60}}}, {}), V{0, 4, 12, 21, 60});
   // Five cycles behind at 10: a gap of 8 keeps its length, one of 9 gives a cycle, one of 33 the rest.
   expect("a badline", landings({{0, {0, 10, 18, 27, 60, 64}}}, {{10, 15}}), V{0, 15, 23, 31, 60, 64});
   expect("a run of stores after it", landings({{0, {0, 4, 8, 12, 16, 30}}}, {{4, 47}}), V{0, 47, 51, 55, 59, 67});
   expect("two badlines", landings({{0, {0, 20, 40, 60, 120, 140, 200}}}, {{20, 40}, {120, 130}}), V{0, 40, 48, 60, 130, 140, 200});
   expect("a pair of writes", landings({{0, {0, 20, 21, 40}}}, {{20, 30}}), V{0, 30, 31, 40});
   // Granted 12 cycles after the call was due.
   expect("a late start", landings({{0, {0, 4, 30, 50}}}, {}, 11), V{12, 16, 30, 50});
   expect("a late start and short gaps", landings({{0, {0, 4, 8, 20}}}, {}, 11), V{12, 16, 20, 28});
   // The delay a call ends with goes on to the next only through the gap between them.
   expect("the next call close behind", landings({{0, {0, 10}}, {14, {0, 20}}}, {{10, 30}}), V{0, 30, 34, 42});
   expect("the next call further on", landings({{0, {0, 10}}, {30, {0, 20}}}, {{10, 30}}), V{0, 30, 38, 50});
   expect("the next call in time", landings({{0, {0, 10}}, {50, {0, 20}}}, {{10, 30}}), V{0, 30, 50, 70});
}

int main()
{
   cases();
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
      assert(in.behind > 1000 && in.caughtUp > 100);
      printf("%s %+.0f ppm: %u writes, %u behind their own time, back to it %u times, %u edges passed over, held cycles kept %.0f %% of the time; with delays %u writes late\n",
             s.busHz == PalHz ? "PAL" : "NTSC", s.ppm, in.writes, in.behind, in.caughtUp, in.edgesMissed, 100 * in.busy / in.held, late.late);
   }
   printf("PASS: hold\n");
   return 0;
}
