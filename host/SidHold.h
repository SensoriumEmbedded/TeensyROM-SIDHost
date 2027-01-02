// SPDX-License-Identifier: MIT
//
// A call's writes on their bus cycles while the player holds the bus (SidBus.h), decided one bus
// cycle at a time. The PHI2 interrupt comes on phi2 rising, but DMAByte's access goes out in the
// phi2-high half after the next phi2 falling, timed from that edge. So each interrupt works out
// from the clock whether the coming edge carries the next write, and waits for the edge only then:
// a held cycle with nothing to do gives the CPU back at once.
//
// DMAByte ends a few dozen ARM cycles before the next edge, less than deciding on that edge takes,
// and the interrupt of the rising edge that came meanwhile enters later still. So a free cycle's
// work goes only on an edge whose next edge carries no write, and a write due on the next cycle is
// reached straight from the access (sidHoldNextToo).
//
// A badline holds a write for up to 43 cycles, and the writes after it keep their distance, as the
// 6510's would. A tune that writes nearly all the time has no pause to end that delay, and each call
// would hand it to the next. So a call that runs behind its own time takes the delay back out of
// its longer gaps (SidHoldMinGap).
//
// Pure: SidBus.h brings the clock and the bus, the native test a model of both.
#pragma once
#include <stdint.h>
#include "SidCalls.h"

struct SidHoldTiming
{
   uint32_t busPerArmQ32;   // the real machine's cycles per ARM cycle, 0.32
   uint32_t halfArm;        // half a bus cycle, in ARM cycles
};

// The real machine's bus cycles in `arm` ARM cycles, to the nearest.
static inline uint32_t sidBusCycles(uint32_t arm, uint32_t busPerArmQ32)
{
   return (uint32_t)(((uint64_t)arm * busPerArmQ32 + 0x80000000u) >> 32);
}

// While a call runs behind, a gap between two writes over this many cycles shrinks, to no less than
// this. A gap up to it keeps its length: a tune times those to the cycle (a run of stores, a
// register pair, the test bit), and a longer one is mostly its own code between them.
enum : uint32_t { SidHoldMinGap = 8 };

struct SidHoldCall
{
   const BusWrite *writes;
   uint32_t due;          // the call's own time
   uint32_t from;         // the earliest its first write may go out: due, or later (sidHoldTakeUp)
   uint32_t lastFell;     // the last falling edge the call was checked on, and its bus cycle, 0 the
   uint32_t lastCycle;    //    call's own first
   uint32_t slip;         // bus cycles the next write is behind the call's own time
   uint16_t waits;        // bus cycles the writes waited for BA
   uint16_t next, count;  // writes made, and the call's
   bool started;
};

// Takes up a call due at `due`, no sooner than `soonest`: the present, or for a call in the same
// hold as the one before, sidHoldAfter.
static inline void sidHoldTakeUp(SidHoldCall &c, const BusWrite *writes, uint16_t count, uint32_t due, uint32_t soonest)
{
   c.writes = writes;
   c.count = count;
   c.due = due;
   c.from = (int32_t)(due - soonest) < 0 ? soonest : due;
   c.slip = 0;
   c.waits = c.next = 0;
   c.started = false;
}

// With the call's writes made: the soonest the next may start, `gapArm` ARM cycles after this one's
// last write in the tune's own time. That gap shrinks as one inside a call does. Half a cycle short
// of it, so the edge it falls on counts.
static inline uint32_t sidHoldAfter(const SidHoldCall &c, int32_t gapArm, const SidHoldTiming &t)
{
   const int32_t most = (int32_t)(SidHoldMinGap * 2 * t.halfArm);
   return c.lastFell + (uint32_t)((gapArm < most ? gapArm : most) - (int32_t)t.halfArm);
}

enum SidHoldStep : uint8_t { SidHoldNothing, SidHoldFree, SidHoldWrite };

// At `now`, in a phi2-high half: what its falling edge may carry. Before the call starts, the first
// write if the edge can be at or after `from` (with a quarter cycle to spare for the poll that sees
// the edge, and the machine's half cycle running a little long); after, the next write if its cycle
// has come. The edge is under half a cycle away, so now plus a quarter cycle rounds to its bus
// cycle wherever in the half `now` is. Counted from the last edge checked, at most a gap between
// two writes back, so the machine's crystal running off its nominal rate cannot move the count.
// Otherwise a free cycle's work, if the edge after this one neither carries a write nor can start
// the call: that edge is at most three half cycles past `now`.
static inline SidHoldStep sidHoldPlan(const SidHoldCall &c, uint32_t now, const SidHoldTiming &t)
{
   const uint32_t h = t.halfArm;
   if (!c.started)
   {
      const int32_t left = (int32_t)(c.from - now);
      if (left <= (int32_t)(h + h / 2)) return SidHoldWrite;
      return left > (int32_t)(3 * h + h / 4) ? SidHoldFree : SidHoldNothing;
   }
   const uint32_t cycle = c.lastCycle + sidBusCycles(now - c.lastFell + h / 2, t.busPerArmQ32);
   const uint32_t want = (uint32_t)c.writes[c.next].offset + c.slip;
   if (cycle >= want) return SidHoldWrite;
   return want > cycle + 1 ? SidHoldFree : SidHoldNothing;
}

// At the phi2 falling `fell`: whether the next write goes out on this bus cycle. The call starts
// on the first falling edge at or after `from`, as far behind its own time as that edge is; each
// write lands on the edge its offset and the slip say, or on the first one after if no interrupt
// took that one. `late` says so, and also a first write whose edge went by.
static inline bool sidHoldWriteNow(SidHoldCall &c, uint32_t fell, const SidHoldTiming &t, bool &late)
{
   bool startedLate = false;
   if (!c.started)
   {
      if ((int32_t)(fell - c.from) < 0) return false;
      const uint32_t h = t.halfArm, poll = h / 8;   // the few counts the poll may see an edge late by
      const uint32_t behind = fell - c.due;
      c.started = true;
      c.lastCycle = c.slip = behind > h + poll ? sidBusCycles(behind - h - poll, t.busPerArmQ32) : 0;   // whole cycles only
      startedLate = fell - c.from > 2 * h + poll;
   }
   else c.lastCycle += sidBusCycles(fell - c.lastFell, t.busPerArmQ32);
   c.lastFell = fell;
   const uint32_t want = (uint32_t)c.writes[c.next].offset + c.slip;
   if (c.lastCycle < want) return false;
   late = startedLate || c.lastCycle > want;
   return true;
}

// Once sidHoldWriteNow has allowed a write: whether the write after it is due on the next bus cycle
// if this one is made.
static inline bool sidHoldNextToo(const SidHoldCall &c)
{
   return c.next + 1 < c.count && (uint32_t)c.writes[c.next + 1].offset + c.slip <= (uint32_t)c.lastCycle + 1;
}

// After the write's DMAByte: made, or refused for BA, when it waits a cycle and the writes after
// it move with it, as the 6510's would have. A write made takes back what the gap to the next one
// has to give. True once every write is made.
static inline bool sidHoldWrote(SidHoldCall &c, bool made)
{
   if (!made)
   {
      c.slip++;
      c.waits++;
      return false;
   }
   if (++c.next >= c.count) return true;
   if (c.slip)
   {
      const uint32_t gap = (uint32_t)c.writes[c.next].offset - c.writes[c.next - 1].offset;
      if (gap > SidHoldMinGap) c.slip -= c.slip < gap - SidHoldMinGap ? c.slip : gap - SidHoldMinGap;
   }
   return false;
}
