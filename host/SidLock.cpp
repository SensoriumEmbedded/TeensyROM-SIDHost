// SPDX-License-Identifier: MIT
// See SidLock.h.
#include "SidLock.h"
// Thread-mode work: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM void SidLock::reset(uint32_t armHz, uint32_t clockHz, uint16_t cpl, uint16_t lpf)
{
   cyclesPerLine = cpl;
   linesPerFrame = lpf;
   nominalQ16 = armPerLineQ16 = (uint32_t)(((uint64_t)armHz * cpl << 16) / clockHz);
   minSpanArm = armHz / 1000 * MinSpanMs;
   maxSpanArm = armHz / 1000 * MaxSpanMs;
   have = anchored = false;
   edges = rejected = 0;
}

FLASHMEM bool SidLock::edge(uint32_t arm, uint8_t low, uint16_t sampleLine, uint32_t sampleArm)
{
   // The sample fell somewhere in its line, so the edge is the start of the line after the
   // whole lines since, or of the one after that.
   const uint32_t since = arm - sampleArm;
   if ((int32_t)since < 0 || (int32_t)since > (int32_t)maxSpanArm || sampleLine >= linesPerFrame)
   {
      rejected++;
      return false;
   }
   const uint32_t whole = (uint32_t)(((uint64_t)since << 16) / armPerLineQ16);
   int32_t line = -1;
   for (uint32_t d = whole ? whole : 1; d <= whole + 1 && line < 0; d++)
      if ((uint8_t)((sampleLine + d) % linesPerFrame) == low) line = (int32_t)((sampleLine + d) % linesPerFrame);
   if (line < 0)
   {
      rejected++;
      return false;
   }
   edges++;
   const uint32_t span = arm - anchorArm;
   if (anchored && (int32_t)span >= (int32_t)minSpanArm && (int32_t)span <= (int32_t)maxSpanArm)
   {
      // The whole lines between the two edges: the estimate's count to the nearest, then the
      // difference between their lines, which the estimate is far closer to than half a frame.
      const int64_t count = (int64_t)((((uint64_t)span << 16) + armPerLineQ16 / 2) / armPerLineQ16);
      int32_t off = (int32_t)(((int64_t)line - anchorLine - count) % linesPerFrame);
      if (off >= linesPerFrame / 2) off -= linesPerFrame;
      else if (off < -(int32_t)(linesPerFrame / 2)) off += linesPerFrame;
      const uint32_t q = (uint32_t)(((uint64_t)span << 16) / (uint64_t)(count + off));
      const uint32_t limit = (uint32_t)((uint64_t)nominalQ16 * MaxPpm / 1000000);
      if (q > nominalQ16 - limit && q < nominalQ16 + limit) armPerLineQ16 = q;
      else rejected++;
      anchorArm = arm;
      anchorLine = (uint16_t)line;
   }
   else if (!anchored || (int32_t)span > (int32_t)maxSpanArm || (int32_t)span < 0)
   {
      anchored = true;
      anchorArm = arm;
      anchorLine = (uint16_t)line;
   }
   have = true;
   edgeArm = arm;
   edgeLine = (uint16_t)line;
   return true;
}

FLASHMEM uint64_t SidLock::align(uint64_t plannedQ16, uint32_t framePos, uint32_t slewCycles) const
{
   const int64_t perCycleQ16 = armPerCycleQ16(), cpfQ16 = (int64_t)cyclesPerLine * linesPerFrame << 16;
   const int64_t sinceQ16 = ((int64_t)(int32_t)((uint32_t)(plannedQ16 >> 16) - edgeArm) << 16) + (int64_t)(plannedQ16 & 0xFFFF);
   const int64_t beamQ16 = ((int64_t)edgeLine * cyclesPerLine << 16) + (sinceQ16 << 16) / perCycleQ16;
   // Half a cycle early: a due time on a phi2 falling could start the call on that cycle or the next.
   int64_t moveQ16 = (((int64_t)framePos << 16) - 0x8000 - beamQ16) % cpfQ16;
   if (moveQ16 < 0) moveQ16 += cpfQ16;
   if (moveQ16 > cpfQ16 - ((int64_t)slewCycles << 16)) moveQ16 -= cpfQ16;
   return plannedQ16 + (uint64_t)((moveQ16 * perCycleQ16) / 65536);
}
