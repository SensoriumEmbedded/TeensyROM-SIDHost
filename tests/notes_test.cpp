// SPDX-License-Identifier: MIT
// SID frequency registers as notes (host/SidNotes.h).
// Build: c++ -std=gnu++17 -I host tests/notes_test.cpp host/SidNotes.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "SidNotes.h"

static uint16_t reg(double hz, uint32_t clock) { return (uint16_t)lround(hz * 16777216.0 / clock); }

int main()
{
   SidNotes pal, ntsc;
   pal.build(985248);
   ntsc.build(1022727);

   // A4 and middle C on both clocks, and the same register a semitone sharp on NTSC.
   assert(pal.note(reg(440.0, 985248)) == 69 && ntsc.note(reg(440.0, 1022727)) == 69);
   assert(pal.note(reg(261.63, 985248)) == 60);
   assert(ntsc.note(reg(440.0, 985248)) == 69 || ntsc.note(reg(440.0, 985248)) == 70);
   assert(pal.note(7493) == 69 && ntsc.note(7493) == 70);   // 440 Hz on PAL is 456.7 Hz on NTSC: A#4

   // A quarter tone either side of A4 decides between its neighbors.
   const double up = 440.0 * pow(2.0, 0.49 / 12), down = 440.0 * pow(2.0, -0.49 / 12);
   assert(pal.note(reg(up, 985248)) == 69 && pal.note(reg(down, 985248)) == 69);
   assert(pal.note(reg(440.0 * pow(2.0, 0.51 / 12), 985248)) == 70);
   assert(pal.note(reg(440.0 * pow(2.0, -0.51 / 12), 985248)) == 68);

   // Every note in reach comes back as itself; the extremes clamp.
   for (uint8_t n = 12; n < 107; n++)
   {
      const double hz = 440.0 * pow(2.0, (n - 69) / 12.0);
      if (hz * 16777216.0 / 985248 < 65535) assert(pal.note(reg(hz, 985248)) == n);
   }
   assert(pal.note(0) == 0 && pal.note(1) == 0);
   assert(pal.note(65535) >= 107 && pal.note(65535) <= 108);   // about 3.85 kHz, near B7

   char name[4];
   SidNotes::name(60, name); assert(!strcmp(name, "C-4"));
   SidNotes::name(70, name); assert(!strcmp(name, "A#4"));
   SidNotes::name(23, name); assert(!strcmp(name, "B-0"));
   SidNotes::name(5, name);  assert(!strcmp(name, "F--"));

   puts("PASS: notes on both clocks, quarter tones, range and names");
   return 0;
}
