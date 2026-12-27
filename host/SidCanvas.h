// SPDX-License-Identifier: MIT
//
// The C64 text screen the host draws: 40x25 characters and their colors, kept on the Teensy
// beside a copy of what the C64 was last sent, so a frame's changes go out as a few runs of
// bytes rather than the whole 2 KB. Plain C++17, no Arduino dependencies: the native tests
// compile this file too. The caller owns the buffers (on the Teensy they live in the RAM2
// arena), so this class holds pointers only.
#pragma once
#include <stddef.h>
#include <stdint.h>

// screen, color, sentScreen and sentColor are 1000 bytes each; stage is 2000, room for every
// cell of both planes, which is the most one diff can hand out.
struct SidCanvasMem { uint8_t *screen, *color, *sentScreen, *sentColor, *stage; };

// One run of bytes to write to the C64: screen RAM or color RAM, never crossing a row.
struct SidSpan
{
   uint16_t addr;
   uint16_t len;
   const uint8_t *data;
};

class SidCanvas
{
public:
   enum : uint16_t { Cols = 40, Rows = 25, Cells = Cols * Rows, ScreenAddr = 0x0400, ColorAddr = 0xD800 };
   enum : uint8_t { Space = 0x20, Solid = 0xA0 };   // screen codes: a blank and a reversed blank

   // Clears the screen to spaces in `color`. What the C64 shows is unknown until sent.
   void init(const SidCanvasMem &mem, uint8_t color);
   void clear(uint8_t color);
   // What the C64 shows is unknown (it was reset, or something else wrote its screen): the next
   // diff sends every row whole, whatever the canvas thinks was sent.
   void invalidate();

   void put(uint8_t col, uint8_t row, uint8_t code, uint8_t color);
   // Writes `s` as screen codes from (col, row) into a field of `width` cells if given: cut to
   // it, or padded with spaces. Clipped at the right edge. Returns the cells written. Bytes above
   // 127 are Windows-1252: a letter shows as its plain letter (or two: AE, OE, SS, TH), the rest
   // as '?'.
   uint8_t text(uint8_t col, uint8_t row, const char *s, uint8_t color, uint8_t width = 0);
   void line(uint8_t row, const char *s, uint8_t color) { text(0, row, s, color, Cols); }
   // `width` cells from (col, row): value/full of them solid in `color`, the rest in `emptyColor`.
   void bar(uint8_t col, uint8_t row, uint8_t width, uint32_t value, uint32_t full, uint8_t color, uint8_t emptyColor);

   uint8_t codeAt(uint8_t col, uint8_t row) const { return m_.screen[row * Cols + col]; }
   uint8_t colorAt(uint8_t col, uint8_t row) const { return m_.color[row * Cols + col]; }

   // The cells that differ from what was sent, as at most `max` spans in row order, each row's
   // screen span before its color span. Two changes `gap` or fewer cells apart share a span:
   // the cells between cost a bus cycle each, which is less than starting another span.
   // Returns the number of spans; with `max` reached, the rest are found by the next call.
   // The spans' bytes are copied as they are now, so drawing may go on while the bus sends
   // them; they stay valid until the next diff().
   size_t diff(SidSpan *out, size_t max, uint8_t gap = 4);
   // Records spans from diff() as now on the C64. Call it only for spans that were written.
   void sent(const SidSpan *spans, size_t n);

   static uint8_t screenCode(char c);
   // A byte above 127 as text() shows it: one or two plain letters, or "?".
   static const char *plainLetters(uint8_t c);

private:
   SidCanvasMem m_{};
   uint64_t unknown_ = 0;   // bit row: that row's screen unknown; bit 32 + row: its colors
};
