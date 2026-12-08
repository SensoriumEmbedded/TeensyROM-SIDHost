// SPDX-License-Identifier: MIT
//
// The oscilloscope's picture: each voice's waveform worked out from the SID model's registers
// (sidTrace), drawn as pixels into character cells (SidPlot) the C64 shows from its RAM
// character set, and the cells' changes handed to the bus as spans, as the text canvas's are.
//
// A trace always starts at phase 0 and covers two periods, so a held note draws the same
// picture every frame and sends nothing: no trigger is needed to keep it still. A synced voice
// covers two of its source's periods, the pitch it sounds at. Noise has no period; its trace is
// the noise register's output over a fixed 16 cycles a sample, from where the model's register
// is. Combined waveforms draw as the model answers them for the chip (SidSynth.h): flat on a 6581,
// whose combinations read 0, the AND of their parts on an 8580. Noise combined with anything, and
// no waveform, draw flat on either: the chips put out next to nothing.
//
// A voice routed through the filter, with a pass band chosen, draws as the filter puts it out
// (SidFilter.h), with the cutoff set against the trace's own rate of 124 samples a period: it
// rounds, spikes or rings as the voice sounds. A bass voice with a high cutoff draws all but
// unfiltered. The filter's state cannot carry over from frame to frame, since each trace starts at
// phase 0: a tone starts from the state its period comes back to, as if it had always played, and
// noise, or a ringed voice whose source never comes round with it, from the state a pass over the
// same samples leaves. Routed with no pass band chosen, a
// voice draws unfiltered, though the chip puts out nothing for it.
//
// Plain C++17: the native tests compile it too. The caller owns the buffers.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "SidCanvas.h"
#include "SidFilter.h"
#include "SidSynth.h"

enum : uint16_t { SidTraceWidth = 248 };
enum : uint8_t { SidTraceHeight = 16 };

// SID 1's filter registers, and the clock the chip runs at, which puts the cutoff against a
// voice's pitch.
struct SidTraceFilter
{
   uint32_t clockHz;
   uint16_t cutoff;                    // 11 bits
   uint8_t resonance, routing, mode;   // $D417's high and low four bits; $D418's high four
   // Whether voice v draws through the filter: routed to it, with a pass band chosen.
   bool filters(uint8_t v) const { return ((routing >> v) & 1) && (mode & SidFilter::Pass); }
};

// Voice v's trace as the model's registers and envelope level are now: SidTraceWidth samples,
// each a pixel row from 0 (top) to SidTraceHeight - 1, the voice's output scaled by its
// envelope about the middle, through the filter if `filter` routes it there.
void sidTrace(const SidSynth &model, uint8_t v, uint8_t out[SidTraceWidth], const SidTraceFilter *filter = nullptr);

// What voice v's trace is drawn from: two equal keys draw the same trace, so a held note need
// not be traced again. The phase is not part of it; a trace always starts at phase 0.
struct SidTraceKey
{
   uint32_t noise;
   uint16_t freq, pw, srcFreq, cutoff;
   uint8_t control, level, srcControl, resonance, mode;
   bool operator==(const SidTraceKey &o) const
   {
      return noise == o.noise && freq == o.freq && pw == o.pw && srcFreq == o.srcFreq && cutoff == o.cutoff &&
             control == o.control && level == o.level && srcControl == o.srcControl && resonance == o.resonance &&
             mode == o.mode;
   }
   bool operator!=(const SidTraceKey &o) const { return !(*this == o); }
};
// The filter's registers are part of it only for a voice the filter draws.
SidTraceKey sidTraceKey(const SidSynth &model, uint8_t v, const SidTraceFilter *filter = nullptr);

// SidPlot's buffers: cells, sent and stage are SidPlot::Bytes each.
struct SidPlotMem { uint8_t *cells, *sent, *stage; };

// Three lanes of 31 x 2 character cells, 248 x 16 pixels each, in the character set at
// CharsetAddr from code $40 up, and after them a few fixed glyphs the caller sets. Code $64 is
// left out: the canvas shows '_' with it, and file names are full of them. A lane's codes run
// down each column and then across, so a column of 16 pixel rows is 16 bytes in a row. The
// buffers are an image of the character set from $40, the bytes of $64 never sent.
class SidPlot
{
public:
   enum : uint16_t { CharsetAddr = 0x2000, FirstCode = 0x40, KeptCode = 0x64, Lanes = 3, Cols = SidTraceWidth / 8, Rows = 2,
                     Cells = Lanes * Cols * Rows, GlyphCode = FirstCode + Cells + 1, Glyphs = 4,
                     Bytes = (GlyphCode + Glyphs - FirstCode) * 8, Addr = CharsetAddr + FirstCode * 8,
                     KeptAt = (KeptCode - FirstCode) * 8 };
   static_assert((KeptCode - FirstCode) % Rows == 0, "the kept code falls between two columns, not inside one");
   static_assert(GlyphCode + Glyphs <= 0x100, "the cells and glyphs fit the character set");

   void init(const SidPlotMem &mem);
   // Glyph i (code GlyphCode + i): eight rows of pixels, the top first. Sent with the cells.
   void glyph(uint8_t i, const uint8_t rows[8]);
   // What the C64's cells hold is unknown: the next diff sends them all.
   void invalidate() { unknown_ = true; }

   // The screen code for a lane's cell at (col, row).
   static uint8_t code(uint8_t lane, uint8_t col, uint8_t row)
   {
      const uint16_t k = (uint16_t)((lane * Cols + col) * Rows + row);
      return (uint8_t)(FirstCode + k + (FirstCode + k >= KeptCode ? 1 : 0));
   }
   // Clears the lane and draws the trace, each sample joined to the one before by a vertical run.
   void draw(uint8_t lane, const uint8_t ys[SidTraceWidth]);
   bool pixel(uint8_t lane, uint16_t x, uint8_t y) const { return column(lane, x >> 3)[y] & (0x80 >> (x & 7)); }

   // As SidCanvas::diff and sent, over the cells' bytes.
   size_t diff(SidSpan *out, size_t max, uint8_t gap = 4);
   void sent(const SidSpan *spans, size_t n);

private:
   uint8_t *column(uint8_t lane, uint8_t col) const { return m_.cells + (code(lane, col, 0) - FirstCode) * 8; }
   SidPlotMem m_{};
   bool unknown_ = true;
};
