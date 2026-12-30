// SPDX-License-Identifier: MIT
// The VIC's sprite DMA rules (host/SidMachine.h, SidMachine::Sprites): the lines a sprite fetches
// on, plain, Y-expanded, and with $D017 cleared in cycle 15 (rule 7a); $D015 cleared while DMA is
// on; a Y the raster meets again while DMA is on; a PAL Y the raster meets twice a frame; the BA
// windows of a set of sprites.
// Build: c++ -std=gnu++17 -I host tests/sprite_test.cpp host/SidMachine.cpp host/SidSynth.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <vector>
#include "SidMachine.h"

using S = SidMachine;

struct Vic
{
   S::Sprites s{};
   uint8_t reg[0x40] = {};
   Vic(uint8_t n, uint8_t y, bool expanded)
   {
      s.ff = 0xFF;
      reg[0x15] = (uint8_t)(1 << n);
      reg[1 + 2 * n] = y;
      reg[0x17] = expanded ? (uint8_t)(1 << n) : 0;
   }
   // One line's events in the VIC's order: cycle 16, the checks in cycles 55 and 56, the fetch.
   uint8_t line(uint32_t raster)
   {
      S::spriteMcbase(s);
      S::spriteCheck(s, reg, (uint8_t)raster);
      S::spriteCheck(s, reg, (uint8_t)raster);
      S::spriteFetch(s, reg[0x17]);
      return s.fetch;
   }
   // $D017's bit cleared, in cycle 15 of the line or later, as SidMachine::vicSprites does it.
   void clearExpand(uint8_t n, bool cycle15)
   {
      const uint8_t bit = (uint8_t)(1 << n);
      reg[0x17] &= (uint8_t)~bit;
      if (cycle15) s.crunch |= (uint8_t)(bit & ~s.ff & s.dma);
      s.ff |= bit;
   }
};

// The lines sprite n fetches on over a PAL frame, or 'count' lines; 'before' runs ahead of each line's
// events.
template <typename F>
static std::vector<uint32_t> fetches(Vic &v, uint8_t n, F before, uint32_t count = 312)
{
   std::vector<uint32_t> lines;
   for (uint32_t l = 0; l < count; l++)
   {
      before(l);
      if (v.line(l % 312) & (1 << n)) lines.push_back(l);
   }
   return lines;
}

static bool run(const std::vector<uint32_t> &lines, uint32_t from, uint32_t count)
{
   if (lines.size() != count) return false;
   for (uint32_t i = 0; i < count; i++) if (lines[i] != from + i) return false;
   return true;
}

int main()
{
   // 21 lines from the one whose low byte is Y, and again a frame later; MC three past MCBASE each time.
   {
      Vic v(0, 100, false);
      std::vector<uint32_t> lines;
      for (uint32_t l = 0; l < 312; l++)
      {
         if (v.line(l) & 1)
         {
            lines.push_back(l);
            assert(v.s.mc[0] == 3 * (l - 99));
         }
      }
      assert(run(lines, 100, 21));
      Vic w(3, 100, false);
      std::vector<uint32_t> again = fetches(w, 3, [](uint32_t) {}, 468);
      assert(again.size() == 42 && again[21] == 412);
   }
   // Y-expanded: each row fetched twice, 42 lines.
   {
      Vic v(5, 100, true);
      assert(run(fetches(v, 5, [](uint32_t) {}), 100, 42));
   }
   // $D015 cleared during DMA: the run goes on to its end, and no new one starts.
   {
      Vic v(2, 100, false);
      assert(run(fetches(v, 2, [&](uint32_t l) { if (l == 105) v.reg[0x15] = 0; }), 100, 21));
   }
   // The raster meets Y again while DMA is on: nothing starts over.
   {
      Vic v(1, 100, false);
      assert(run(fetches(v, 1, [&](uint32_t l) { if (l == 110) v.reg[3] = 110; }), 100, 21));
   }
   // A PAL Y under 56: lines Y and 256 + Y.
   {
      Vic v(4, 20, false);
      std::vector<uint32_t> lines = fetches(v, 4, [](uint32_t) {});
      assert(lines.size() == 42 && lines[0] == 20 && lines[20] == 40 && lines[21] == 276 && lines[41] == 296);
   }
   // $D017 cleared in cycle 15 of the line after the start, with the flip-flop clear: MCBASE becomes
   // (%101010 & (MCBASE & MC)) | (%010101 & (MCBASE | MC)) = 1, and from there it steps by 3 through
   // 64 to 63: 43 lines. Cleared later in the line, the flip-flop is set and MCBASE takes MC: 21 lines.
   {
      Vic v(6, 100, true);
      std::vector<uint32_t> lines = fetches(v, 6, [&](uint32_t l) { if (l == 101) v.clearExpand(6, true); });
      assert(run(lines, 100, 43));
      Vic w(6, 100, true);
      assert(run(fetches(w, 6, [&](uint32_t l) { if (l == 101) w.clearExpand(6, false); }), 100, 21));
   }
   // BA windows: five cycles a sprite, two apart, from the check's cycle.
   assert(S::spriteWindows(0x01) == 0x1F);
   assert(S::spriteWindows(0x80) == 0x1Fu << 14);
   assert(S::spriteWindows(0x05) == 0x1FF);                 // one sprite off between: no gap
   assert(S::spriteWindows(0x09) == (0x1Fu | 0x1Fu << 6));  // two off between: one cycle free
   assert(S::spriteWindows(0xFF) == 0x7FFFF);
   printf("PASS: sprites\n");
   return 0;
}
