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

struct SidHoldCall
{
   const BusWrite *writes;
   uint32_t due;          // the call's time, or the present if that had gone by when the call was taken up
   uint32_t startedAt;    // the phi2 falling its first write was due on, once started
   uint32_t lastFell;     // the last falling edge the call was checked on, and its bus cycle
   uint16_t lastCycle;
   uint16_t next, count;  // writes made, and the call's
   uint16_t slip;         // bus cycles the writes waited for BA
   bool started;
};

enum SidHoldStep : uint8_t { SidHoldNothing, SidHoldFree, SidHoldWrite };

// At `now`, in a phi2-high half: what its falling edge may carry. Before the call starts, the first
// write if the edge can be at or after `due` (with a quarter cycle to spare for the poll that sees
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
      const int32_t left = (int32_t)(c.due - now);
      if (left <= (int32_t)(h + h / 2)) return SidHoldWrite;
      return left > (int32_t)(3 * h + h / 4) ? SidHoldFree : SidHoldNothing;
   }
   const uint32_t cycle = c.lastCycle + sidBusCycles(now - c.lastFell + h / 2, t.busPerArmQ32);
   const uint32_t want = (uint32_t)c.writes[c.next].offset + c.slip;
   if (cycle >= want) return SidHoldWrite;
   return want > cycle + 1 ? SidHoldFree : SidHoldNothing;
}

// At the phi2 falling `fell`: whether the next write goes out on this bus cycle. The call starts
// on the first falling edge at or after `due`; each write lands on the edge its offset and the
// slip say, or on the first one after if no interrupt took that one. `late` says so, and also a
// first write whose edge went by, which moves the whole call.
static inline bool sidHoldWriteNow(SidHoldCall &c, uint32_t fell, const SidHoldTiming &t, bool &late)
{
   bool startedLate = false;
   if (!c.started)
   {
      if ((int32_t)(fell - c.due) < 0) return false;
      c.started = true;
      c.startedAt = fell;
      startedLate = fell - c.due > 2 * t.halfArm + t.halfArm / 8;   // over a cycle: past the poll's few counts
   }
   const uint32_t cycle = sidBusCycles(fell - c.startedAt, t.busPerArmQ32), want = (uint32_t)c.writes[c.next].offset + c.slip;
   c.lastFell = fell;
   c.lastCycle = (uint16_t)cycle;
   if (cycle < want) return false;
   late = startedLate || cycle > want;
   return true;
}

// Once sidHoldWriteNow has allowed a write: whether the write after it is due on the next bus cycle
// if this one is made.
static inline bool sidHoldNextToo(const SidHoldCall &c)
{
   return c.next + 1 < c.count && (uint32_t)c.writes[c.next + 1].offset + c.slip <= (uint32_t)c.lastCycle + 1;
}

// After the write's DMAByte: made, or refused for BA, when it waits a cycle and the writes after
// it move with it, as the 6510's would have. True once every write is made.
static inline bool sidHoldWrote(SidHoldCall &c, bool made)
{
   if (made) c.next++;
   else c.slip++;
   return c.next >= c.count;
}
