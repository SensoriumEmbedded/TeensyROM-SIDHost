// SPDX-License-Identifier: MIT
// See SidSpeed.h.
#include <stdio.h>
#include "SidSpeed.h"
// Thread-mode work: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM bool SidSpeed::change(Change c, uint32_t frameCycles)
{
   int32_t next = adjust;
   bool nextLog = log;
   switch (c)
   {
      case IncMajor: next += Major; break;
      case DecMajor: next -= Major; break;
      case IncMinor: next += Minor; break;
      case DecMinor: next -= Minor; break;
      case Default: next = 0; break;
      case ToggleLog: next = 0; nextLog = !log; break;
   }
   if (next < INT16_MIN || next > INT16_MAX) return false;
   return set((int16_t)next, nextLog, frameCycles);
}

// p = adjust / 25600. Linear: rate = 1 + p = (25600 + adjust) / 25600. Log: rate = 1 / (1 - p) =
// 25600 / (25600 - adjust). The player's timer is the frame's length over the rate.
FLASHMEM bool SidSpeed::set(int16_t a, bool l, uint32_t frameCycles)
{
   const int64_t whole = 100 * Percent;
   const int64_t num = l ? whole : whole + a, den = l ? whole - a : whole;
   if (num <= 0 || den <= 0) return false;
   const uint64_t r = (uint64_t)((num << 16) / den);
   const uint64_t timer = ((uint64_t)frameCycles << 16) / (r ? r : 1);
   if (r == 0 || r > MaxRate || timer < 1 || timer > 0xFFFF) return false;
   adjust = a;
   log = l;
   rate = (uint32_t)r;
   inverse = (uint32_t)(((uint64_t)Unit << 16) / rate);
   return true;
}

FLASHMEM void SidSpeed::retime(SidFrame &f) const
{
   int32_t shift = 0;   // where the play call under way moved
   for (uint16_t i = 0; i < f.callCount; i++)
   {
      SidCall &c = f.calls[i];
      if (c.playStart || i == 0) shift = (int32_t)scaled(c.frameAt) - c.frameAt;
      const int32_t at = c.frameAt + shift;
      c.at = (uint16_t)(at > 0xFFFF ? 0xFFFF : at);
   }
}

FLASHMEM void SidSpeed::text(char *out, size_t cap) const
{
   const uint32_t hundredths = (uint32_t)(((uint64_t)rate * 10000 + Unit / 2) >> 16);
   snprintf(out, cap, "%lu.%02lu%% %s", (unsigned long)(hundredths / 100), (unsigned long)(hundredths % 100), log ? "Log" : "Lin");
}
