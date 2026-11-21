// SPDX-License-Identifier: MIT
//
// The register view: each voice's registers in hex with its waveform and gate, a light per
// register that fades in the frames after it is written, the filter, and a pitch bar per
// voice. ROM characters only. It draws in SidVisual's rows (VisFirstRow to VisLastRow).
#pragma once
#include <stdio.h>
#include "SidCanvas.h"
#include "SidState.h"

namespace VisLights
{
   enum : uint8_t { Head = 8, Voice1 = 9, FilterRow = 13, Bar1 = 15, Levels = 18, LightCol = 33 };
   static const uint8_t VoiceColor[3] = {3, 13, 10};   // cyan, light green, light red

   static FLASHMEM uint8_t lightColor(uint8_t age)
   {
      if (age == 0) return 1;      // white: written this frame
      if (age == 1) return 7;      // yellow
      if (age < 4) return 8;       // orange
      if (age < 8) return 2;       // red
      if (age < 16) return 9;      // brown
      return 11;                   // dark grey: long ago, or never
   }

   // Pitch on a log scale: four steps an octave of the frequency register, from $0040 up.
   static FLASHMEM uint8_t pitchLevel(uint16_t f)
   {
      if (f < 0x40) return 0;
      uint8_t msb = 15;
      while (!(f & (1u << msb))) msb--;
      return (uint8_t)((msb - 6) * 4 + ((f >> (msb - 2)) & 3) + 1);   // 1-40
   }

   static FLASHMEM void flags(char *out, uint8_t ctl)
   {
      out[0] = ctl & SidState::Tri ? 'T' : '.';
      out[1] = ctl & SidState::Saw ? 'S' : '.';
      out[2] = ctl & SidState::Pulse ? 'P' : '.';
      out[3] = ctl & SidState::Noise ? 'N' : '.';
      out[4] = ' ';
      out[5] = ctl & SidState::Ring ? 'R' : '.';
      out[6] = ctl & SidState::Sync ? 'Y' : '.';
      out[7] = ctl & SidState::Test ? 'X' : '.';
      out[8] = ' ';
      out[9] = ctl & SidState::Gate ? 'G' : '.';
      out[10] = 0;
   }

   static FLASHMEM void enter(SidCanvas &c)
   {
      c.line(Head, "   Freq PW  Ct AD SR Wave Mod G", 12);
      c.text(LightCol, Head, "Written", 12);
      for (uint8_t v = 0; v < 3; v++)
      {
         char label[3] = {'V', (char)('1' + v), 0};
         c.text(0, Voice1 + v, label, VoiceColor[v]);
         c.text(0, Bar1 + v, label, VoiceColor[v]);
      }
      c.text(0, Levels, "Cut", 12);
      c.text(21, Levels, "Vol", 12);
   }

   static FLASHMEM void frame(const SidState &s, SidCanvas &c)
   {
      char line[41], f[11];
      for (uint8_t v = 0; v < 3; v++)
      {
         flags(f, s.control(v));
         snprintf(line, sizeof line, "%04X %03X %02X %02X %02X %s", s.freq(v), s.pulse(v), s.control(v),
                  s.attackDecay(v), s.sustainRelease(v), f);
         c.text(3, Voice1 + v, line, 1, 29);
         for (uint8_t r = 0; r < 7; r++) c.put(LightCol + r, Voice1 + v, SidCanvas::Solid, lightColor(s.age[v * 7 + r]));
         c.bar(3, Bar1 + v, 37, pitchLevel(s.freq(v)), 40, s.gate(v) ? VoiceColor[v] : 12, 11);
      }
      const uint8_t in = s.filtered(), mode = s.mode();
      snprintf(line, sizeof line, "Cut %03X Res %X In %c%c%c%c %c%c%c%c Vol %X", s.cutoff(), s.resonance(),
               in & 1 ? '1' : '.', in & 2 ? '2' : '.', in & 4 ? '3' : '.', in & 8 ? 'E' : '.',
               mode & 0x10 ? 'L' : '.', mode & 0x20 ? 'B' : '.', mode & 0x40 ? 'H' : '.', mode & 0x80 ? '3' : '.',
               s.volume());
      c.text(0, FilterRow, line, 1, 32);
      for (uint8_t r = 0; r < 4; r++) c.put(LightCol + r, FilterRow, SidCanvas::Solid, lightColor(s.age[21 + r]));
      c.bar(4, Levels, 16, s.cutoff(), 0x7FF, 15, 11);
      c.bar(25, Levels, 15, s.volume(), 15, 15, 11);
   }
}
