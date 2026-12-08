// SPDX-License-Identifier: MIT
//
// The oscilloscope view: a lane per voice, its waveform over two periods scaled by its envelope
// (SidScope.h) and through the filter if the voice is routed to it, from a SID model the host
// feeds with the writes as they are played. The lanes are plot cells in the RAM character set, which the host points the VIC at while this view
// shows; the labels use codes below $40, which keep their ROM shapes there, and the plot's
// glyphs. Beside each lane: the voice's name with ring and sync as letters, and under it its four
// waveforms, every other column; selected ones are lit. A released voice's lane and name are in
// its darker color. It draws in the view rows (ViewFirstRow to ViewLastRow).
#pragma once
#include "SidCanvas.h"
#include "SidScope.h"
#include "SidState.h"
#include "SidSynth.h"
#include "VisColors.h"

namespace VisScope
{
   enum : uint8_t { LaneCol = 8, RingCol = 5, SyncCol = 6, LitColor = 1, UnlitColor = 12 };
   static const uint8_t LaneRow[3] = {9, 12, 15};
   // Triangle, saw, pulse and noise, in the order of their control register bits from bit 4.
   static const uint8_t WaveGlyph[SidPlot::Glyphs][8] PROGMEM = {
      {0x00, 0x00, 0x00, 0x10, 0x28, 0x44, 0x82, 0x00},
      {0x00, 0x00, 0x04, 0x0C, 0x14, 0x24, 0xC6, 0x00},
      {0x00, 0x00, 0x38, 0x28, 0x28, 0x28, 0xEE, 0x00},
      {0x00, 0x00, 0x44, 0x10, 0x84, 0x22, 0x08, 0x00},
   };

   static SidSynth Model;   // every voice kept, fed by the host with the frames as played
   static SidPlot Plot;
   static SidTraceKey Traced[3];   // what each lane was last drawn from
   static uint8_t TracedLanes;     // bit v: Traced[v] is what lane v shows
   static uint32_t ClockHz = 985248;   // the real machine's: the chip's filter cutoff is in its Hz

   static FLASHMEM void setClock(uint32_t clockHz) { ClockHz = clockHz; }

   static FLASHMEM void init(const SidPlotMem &mem)
   {
      Plot.init(mem);
      for (uint8_t i = 0; i < SidPlot::Glyphs; i++) Plot.glyph(i, WaveGlyph[i]);
   }

   static FLASHMEM void enter(SidCanvas &c)
   {
      TracedLanes = 0;
      for (uint8_t v = 0; v < 3; v++)
         for (uint8_t col = 0; col < SidPlot::Cols; col++)
            for (uint8_t row = 0; row < SidPlot::Rows; row++)
               c.put(LaneCol + col, LaneRow[v] + row, SidPlot::code(v, col, row), VisColors::Voice[v]);
   }

   static FLASHMEM void frame(const SidState &s, SidCanvas &c)
   {
      uint8_t ys[SidTraceWidth];
      SidTraceFilter filter;
      filter.clockHz = ClockHz;
      filter.cutoff = s.cutoff();
      filter.resonance = s.resonance();
      filter.routing = s.filtered();
      filter.mode = s.mode();
      for (uint8_t v = 0; v < 3; v++)
      {
         const SidTraceKey key = sidTraceKey(Model, v, &filter);
         if (!(TracedLanes & (1 << v)) || key != Traced[v])
         {
            sidTrace(Model, v, ys, &filter);
            Plot.draw(v, ys);
            Traced[v] = key;
            TracedLanes |= (uint8_t)(1 << v);
         }
         const uint8_t color = VisColors::drawn(v, s.muted, s.gate(v));
         for (uint8_t col = 0; col < SidPlot::Cols; col++)
            for (uint8_t row = 0; row < SidPlot::Rows; row++)
               c.put(LaneCol + col, LaneRow[v] + row, SidPlot::code(v, col, row), color);
         const char label[3] = {'V', (char)('1' + v), 0};
         const uint8_t ctl = s.control(v), row = LaneRow[v] + 1;
         c.text(0, LaneRow[v], label, VisColors::name(v, s.muted, s.gate(v)), RingCol);
         c.put(RingCol, LaneRow[v], SidCanvas::screenCode('R'), ctl & SidState::Ring ? LitColor : UnlitColor);
         c.put(SyncCol, LaneRow[v], SidCanvas::screenCode('S'), ctl & SidState::Sync ? LitColor : UnlitColor);
         for (uint8_t i = 0; i < SidPlot::Glyphs; i++)
         {
            c.put(i * 2, row, (uint8_t)(SidPlot::GlyphCode + i), ctl & (0x10 << i) ? LitColor : UnlitColor);
            if (i + 1 < SidPlot::Glyphs) c.put(i * 2 + 1, row, SidCanvas::Space, UnlitColor);
         }
      }
   }
}
