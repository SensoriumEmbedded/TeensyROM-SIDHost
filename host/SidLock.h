// SPDX-License-Identifier: MIT
//
// The phase lock. When the tune's standard is the machine's and it plays at its own speed, an
// emulated cycle and a real one are the same length, so each frame can be queued to start when
// the real beam is where the emulated beam was at the frame's first cycle. The real badlines then
// fall on the stalls the emulated ones already put in the calls, and a write waits for BA once,
// not twice.
//
// The player (SidBus.h) reports where a real line began: the phi2 falling of the first bus cycle
// whose read of $D012 showed the new line, the low byte it read, and the hold's own raster read,
// which says which line has that low byte. Two edges far enough apart give the real machine's
// line length, so the replay runs on the machine's crystal, as the tune would on the C64 itself.
// Thread mode only.

#pragma once
#include <stdint.h>

struct SidLock
{
   // Two edges measure the line length over at least MinSpanMs, so the timing of either moves it by
   // a few parts in ten million, and at most MaxSpanMs, which keeps ARM-cycle differences, and
   // align's arithmetic on them, well inside their range.
   static constexpr uint32_t MinSpanMs = 250, MaxSpanMs = 1000;
   // A line length further than this from the standard's is another standard's, or a misread.
   static constexpr uint32_t MaxPpm = 500;

   uint16_t cyclesPerLine = 0, linesPerFrame = 0;
   uint32_t nominalQ16 = 0;       // ARM cycles per line at the standard's clock, 16.16
   uint32_t armPerLineQ16 = 0;    // the machine's, once measured
   uint32_t minSpanArm = 0, maxSpanArm = 0;
   bool have = false;             // an edge to align to
   uint32_t edgeArm = 0;
   uint16_t edgeLine = 0;
   bool anchored = false;         // an earlier edge to measure the line length from
   uint32_t anchorArm = 0;
   uint16_t anchorLine = 0;
   uint32_t edges = 0, rejected = 0;

   void reset(uint32_t armHz, uint32_t clockHz, uint16_t cpl, uint16_t lpf);

   uint32_t armPerCycleQ16() const { return armPerLineQ16 / cyclesPerLine; }

   // Whether the edge is recent enough for align at `at`.
   bool near(uint32_t at) const
   {
      const int32_t d = (int32_t)(at - edgeArm);
      return have && d < (int32_t)maxSpanArm && d > -(int32_t)maxSpanArm;
   }

   // Drops the edge, and the one the line length is measured from, once they are maxSpanArm or
   // more before `at`. Called for every frame: an ARM-cycle difference comes round again after
   // 2^32 cycles, 5.3 s, and an edge that old would read as a new one.
   void expire(uint32_t at)
   {
      if (have && (int32_t)(at - edgeArm) >= (int32_t)maxSpanArm) have = false;
      if (anchored && (int32_t)(at - anchorArm) >= (int32_t)maxSpanArm) anchored = false;
   }

   // Drops both, after a gap expire did not see: a pause.
   void forget() { have = anchored = false; }

   // A line began at `arm` with `low` in $D012; the hold read line sampleLine at sampleArm before
   // it. False, with nothing taken, when no line after the sample has that low byte.
   bool edge(uint32_t arm, uint8_t low, uint16_t sampleLine, uint32_t sampleArm);

   // The base, 16.16, at which a frame whose first cycle the emulated beam met framePos cycles
   // into its frame starts with the real beam there, so the first bus cycle at or after each
   // call's due time is the real cycle the emulated one was. From `planned`, a move of at most
   // slewCycles either way, or else the next such time after it. Needs near(planned).
   uint64_t align(uint64_t plannedQ16, uint32_t framePos, uint32_t slewCycles) const;
};
