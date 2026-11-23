// SPDX-License-Identifier: MIT
//
// The spectrum view: SID 1's output in 20 bands from 50 Hz to 8 kHz (SidSpectrum.h), a bar each,
// from the same SID model the scope draws, sampled through each frame as it is played. The
// bars use the ROM's block characters, so the VIC keeps the ROM character set. Each bar is a
// column with a blank one beside it, green, then yellow, then red toward the top, with its peak
// held in white. It draws in the view rows (ViewFirstRow to ViewLastRow): the bars down to
// BottomRow, the frequencies under them.
#pragma once
#include "SidCanvas.h"
#include "SidSpectrum.h"
#include "SidState.h"

namespace VisSpectrum
{
   enum : uint8_t { BottomRow = 17, LabelRow = 18, Pitch = 2, PeakColor = 1 };
   static_assert(SidSpectrum::Bands * Pitch <= SidCanvas::Cols, "the bars fit the screen");

   static SidSpectrum Spectrum;   // fed by the host from the model, while this view shows
   static SidBars Bars;

   // A row's color, counted from the bottom.
   static FLASHMEM uint8_t rowColor(uint8_t row) { return row >= 8 ? 10 : row >= 5 ? 7 : 5; }

   static FLASHMEM void enter(SidCanvas &c)
   {
      Bars.reset();
      Spectrum.discard();   // what it sampled when last shown is long gone
      struct Mark { float hz; const char *text; };
      static const Mark Marks[] PROGMEM = {{50, "50"}, {100, "100"}, {200, "200"}, {500, "500"}, {1000, "1K"}, {2000, "2K"}, {5000, "5K"}};
      for (const Mark &m : Marks) c.text((uint8_t)(SidSpectrum::bandOf(m.hz) * Pitch), LabelRow, m.text, 12);
   }

   static FLASHMEM void frame(const SidState &, SidCanvas &c)
   {
      float db[SidSpectrum::Bands];
      Spectrum.analyze(db);
      Bars.update(db);
      // A peak above the bar is a line at its height; one in the bar's top cell turns that cell
      // white, as a cell holds one character.
      for (uint8_t b = 0; b < SidSpectrum::Bands; b++)
      {
         const uint8_t level = Bars.level[b], peak = Bars.peak[b];
         const uint8_t topRow = level ? (uint8_t)((level - 1) / 8) : SidBars::Rows;
         const uint8_t peakRow = peak > level ? (uint8_t)((peak - 1) / 8) : SidBars::Rows;
         for (uint8_t row = 0; row < SidBars::Rows; row++)
         {
            uint8_t code = SidBars::cell(level, row), color = rowColor(row);
            if (row == peakRow)
            {
               if (row != topRow) code = SidBars::peakMark(peak);
               color = PeakColor;
            }
            c.put((uint8_t)(b * Pitch), (uint8_t)(BottomRow - row), code, color);
         }
      }
   }
}
