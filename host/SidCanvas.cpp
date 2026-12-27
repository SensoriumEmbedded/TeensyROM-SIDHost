// SPDX-License-Identifier: MIT
// See SidCanvas.h.
#include <string.h>
#include "SidCanvas.h"
// Thread-mode drawing: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

FLASHMEM void SidCanvas::init(const SidCanvasMem &mem, uint8_t color)
{
   m_ = mem;
   clear(color);
   invalidate();
}

FLASHMEM void SidCanvas::clear(uint8_t color)
{
   memset(m_.screen, Space, Cells);
   memset(m_.color, color & 0x0F, Cells);
}

FLASHMEM void SidCanvas::invalidate()
{
   const uint64_t rows = (1ull << Rows) - 1;
   unknown_ = rows | rows << 32;
}

FLASHMEM void SidCanvas::put(uint8_t col, uint8_t row, uint8_t code, uint8_t color)
{
   if (col >= Cols || row >= Rows) return;
   m_.screen[row * Cols + col] = code;
   m_.color[row * Cols + col] = color & 0x0F;
}

// A Windows-1252 byte above 127 as plain letters, since the character set has no accents: HVSC's
// header strings use that code page. Two letters for a ligature, sharp s or thorn.
FLASHMEM const char *SidCanvas::plainLetters(uint8_t c)
{
   // $C0-$DF; $E0-$FE are their lowercase forms, which show as the same capitals.
   static const char Accented[32][3] PROGMEM = {
      "A", "A", "A", "A", "A", "A", "AE", "C", "E", "E", "E", "E", "I", "I", "I", "I",
      "D", "N", "O", "O", "O", "O", "O", "?", "O", "U", "U", "U", "U", "Y", "TH", "SS",
   };
   if (c >= 0xC0) return c == 0xFF ? "Y" : Accented[c & 0x1F];
   switch (c)
   {
   case 0x8A: case 0x9A: return "S";
   case 0x8C: case 0x9C: return "OE";
   case 0x8E: case 0x9E: return "Z";
   case 0x9F: return "Y";
   case 0xAA: return "A";
   case 0xBA: return "O";
   }
   return "?";
}

FLASHMEM uint8_t SidCanvas::text(uint8_t col, uint8_t row, const char *s, uint8_t color, uint8_t width)
{
   uint8_t n = 0;
   const auto room = [&] { return col + n < Cols && (!width || n < width); };
   for (; *s && room(); s++)
   {
      if ((uint8_t)*s < 0x80)
      {
         put(col + n++, row, screenCode(*s), color);
         continue;
      }
      for (const char *p = plainLetters((uint8_t)*s); *p && room(); p++) put(col + n++, row, screenCode(*p), color);
   }
   for (; col + n < Cols && n < width; n++) put(col + n, row, Space, color);
   return n;
}

FLASHMEM void SidCanvas::bar(uint8_t col, uint8_t row, uint8_t width, uint32_t value, uint32_t full,
                             uint8_t color, uint8_t emptyColor)
{
   const uint32_t lit = full ? (uint64_t)(value < full ? value : full) * width / full : 0;
   for (uint8_t i = 0; i < width; i++) put(col + i, row, Solid, i < lit ? color : emptyColor);
}

FLASHMEM size_t SidCanvas::diff(SidSpan *out, size_t max, uint8_t gap)
{
   size_t n = 0;
   uint8_t *stage = m_.stage;
   for (uint8_t row = 0; row < Rows; row++)
      for (uint8_t plane = 0; plane < 2; plane++)
      {
         const uint8_t *now = (plane ? m_.color : m_.screen) + row * Cols;
         const uint8_t *was = (plane ? m_.sentColor : m_.sentScreen) + row * Cols;
         const uint16_t base = (plane ? ColorAddr : ScreenAddr) + row * Cols;
         const bool whole = unknown_ >> (plane * 32 + row) & 1;
         int start = -1, last = -1;
         for (uint8_t c = 0; c <= Cols; c++)
         {
            const bool changed = c < Cols && (whole || now[c] != was[c]);
            if (start >= 0 && (c == Cols || (changed && c - last - 1 > gap)))
            {
               if (n == max) return n;
               const uint16_t len = last - start + 1;
               memcpy(stage, now + start, len);
               out[n++] = {(uint16_t)(base + start), len, stage};
               stage += len;
               start = -1;
            }
            if (changed) { if (start < 0) start = c; last = c; }
         }
      }
   return n;
}

FLASHMEM void SidCanvas::sent(const SidSpan *spans, size_t n)
{
   for (size_t i = 0; i < n; i++)
   {
      const SidSpan &s = spans[i];
      const bool color = s.addr >= ColorAddr;
      const uint16_t at = s.addr - (color ? ColorAddr : ScreenAddr);
      memcpy((color ? m_.sentColor : m_.sentScreen) + at, s.data, s.len);
      if (at % Cols == 0 && s.len == Cols) unknown_ &= ~(1ull << ((color ? 32 : 0) + at / Cols));
   }
}

// The default (uppercase/graphics) character set. Letters of either case show as capitals.
FLASHMEM uint8_t SidCanvas::screenCode(char c)
{
   if (c >= 'a' && c <= 'z') return c - 'a' + 1;
   if (c >= '@' && c <= '^') return c - '@';   // '^' is the up arrow, as the C64 shows that key
   if (c >= ' ' && c <= '?') return c;
   if (c == '_') return 0x64;   // no underscore in the character set; the low line graphic is closest
   return '?';
}
