// SPDX-License-Identifier: MIT
// The host's text canvas (host/SidCanvas.h): what it draws, and the spans its diff hands the bus.
// Build: c++ -std=gnu++17 -I host tests/canvas_test.cpp host/SidCanvas.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "SidCanvas.h"

static uint8_t screen[1000], color[1000], sentScreen[1000], sentColor[1000], stage[2000];
static SidSpan spans[2000];

static size_t sendAll(SidCanvas &c, uint8_t gap = 4)
{
   const size_t n = c.diff(spans, sizeof spans / sizeof spans[0], gap);
   c.sent(spans, n);
   return n;
}

int main()
{
   SidCanvas c;
   c.init({screen, color, sentScreen, sentColor, stage}, 14);
   assert(c.codeAt(0, 0) == SidCanvas::Space && c.colorAt(39, 24) == 14);

   // Unknown after init: every row whole, screen then colors, in row order.
   size_t n = c.diff(spans, 2000);
   assert(n == 50);
   for (size_t i = 0; i < n; i++)
   {
      const uint16_t base = (i & 1 ? SidCanvas::ColorAddr : SidCanvas::ScreenAddr) + (i / 2) * 40;
      assert(spans[i].addr == base && spans[i].len == 40);
   }
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // One cell: one byte of each plane, at its address.
   c.put(5, 3, 0x01, 2);
   n = c.diff(spans, 2000);
   assert(n == 2 && spans[0].addr == 0x0400 + 3 * 40 + 5 && spans[0].len == 1 && spans[0].data[0] == 0x01);
   assert(spans[1].addr == 0xD800 + 3 * 40 + 5 && spans[1].len == 1 && spans[1].data[0] == 2);
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // The same cell again, or a color differing only in the nibble color RAM does not keep: nothing.
   c.put(5, 3, 0x01, 0x12);
   assert(c.diff(spans, 2000) == 0);

   // Two changes two cells apart share a span at gap 4 or 2 and not at gap 1; the color plane is unchanged.
   c.put(0, 7, 'X' - '@', 14);
   c.put(3, 7, 'Y' - '@', 14);
   n = c.diff(spans, 2000, 4);
   assert(n == 1 && spans[0].addr == 0x0400 + 7 * 40 && spans[0].len == 4);
   assert(spans[0].data[0] == 24 && spans[0].data[1] == SidCanvas::Space && spans[0].data[3] == 25);
   assert(c.diff(spans, 2000, 2) == 1);   // exactly `gap` cells between still share
   n = c.diff(spans, 2000, 1);
   assert(n == 2 && spans[0].len == 1 && spans[1].addr == 0x0400 + 7 * 40 + 3);
   sendAll(c);

   // A span never crosses a row, even with the cells adjacent in memory.
   c.put(39, 9, 1, 14);
   c.put(0, 10, 1, 14);
   n = c.diff(spans, 2000, 40);
   assert(n == 2 && spans[0].addr == 0x0400 + 9 * 40 + 39 && spans[1].addr == 0x0400 + 10 * 40);
   sendAll(c);

   // A cap on spans: the rest wait for the next diff, and only what was sent stops being different.
   for (uint8_t row = 0; row < 10; row++) c.put(1, row, 0x30, 6);
   n = c.diff(spans, 7);
   assert(n == 7);
   c.sent(spans, n);
   n = c.diff(spans, 2000);
   assert(n == 13 && spans[0].addr == 0xD800 + 3 * 40 + 1);
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // Text: screen codes, padding to a width, clipping at the right edge.
   assert(c.text(0, 12, "Ab_?~", 1, 8) == 8);
   assert(c.codeAt(0, 12) == 1 && c.codeAt(1, 12) == 2 && c.codeAt(2, 12) == 0x64 && c.codeAt(3, 12) == '?' &&
          c.codeAt(4, 12) == '?' && c.codeAt(7, 12) == SidCanvas::Space);
   assert(c.text(36, 13, "ABCDEFG", 1) == 4 && c.codeAt(39, 13) == 4);
   // A field cuts a longer string, leaving the cells after it alone.
   assert(c.text(20, 12, "LONGNAME^", 1, 4) == 4 && c.codeAt(23, 12) == 'G' - '@' && c.codeAt(24, 12) == SidCanvas::Space);
   assert(c.text(30, 12, "^", 1) == 1 && c.codeAt(30, 12) == 0x1E);   // the up arrow
   // Windows-1252 letters as plain letters, two for a ligature, sharp s or thorn; other bytes
   // above 127 as '?'. Cut by the field and the edge in the middle of two letters.
   const auto shows = [&](uint8_t col, uint8_t row, const char *want) {
      for (uint8_t i = 0; want[i]; i++)
         if (c.codeAt(col + i, row) != SidCanvas::screenCode(want[i])) return false;
      return true;
   };
   assert(c.text(0, 15, "\xC1""d\xE1m D\xE1vidovics", 1) == 15 && shows(0, 15, "ADAM DAVIDOVICS"));
   assert(c.text(0, 15, "Gr\xF6\xDF""e \xC6\xE6\xDE\xFE \xD8\xF8\xFF", 1) == 19 && shows(0, 15, "GROSSE AEAETHTH OOY"));
   assert(c.text(0, 15, "\x8A\x9E\x9F\x8C\x9C\xAA\xBA \xD7\xF7\xB0\x80", 1, 40) == 40 && shows(0, 15, "SZYOEOEAO ????"));
   assert(c.codeAt(14, 15) == SidCanvas::Space);
   assert(c.text(0, 15, "A\xDF", 1, 2) == 2 && shows(0, 15, "AS"));
   assert(c.text(39, 15, "\xC6", 1) == 1 && c.codeAt(39, 15) == 1);
   c.line(14, "HI", 5);
   assert(c.codeAt(1, 14) == 9 && c.codeAt(39, 14) == SidCanvas::Space && c.colorAt(39, 14) == 5);
   c.put(40, 0, 1, 1);   // off the screen: ignored
   c.put(0, 25, 1, 1);
   sendAll(c);

   // A bar: value/full of the cells lit, clamped, and none for a zero full scale.
   c.bar(0, 16, 10, 3, 10, 5, 11);
   assert(c.colorAt(2, 16) == 5 && c.colorAt(3, 16) == 11 && c.codeAt(9, 16) == SidCanvas::Solid);
   c.bar(0, 17, 10, 99, 10, 5, 11);
   assert(c.colorAt(9, 17) == 5);
   c.bar(0, 18, 10, 5, 0, 5, 11);
   assert(c.colorAt(0, 18) == 11);
   sendAll(c);

   // Invalidated: rows go out whole although nothing changed, and a row sent in part stays unknown.
   c.invalidate();
   n = c.diff(spans, 2000);
   assert(n == 50);
   spans[0].len = 10;   // only part of row 0's screen was written
   c.sent(spans, n);
   n = c.diff(spans, 2000);
   assert(n == 1 && spans[0].addr == 0x0400 && spans[0].len == 40);
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // Spans carry the bytes as diff() found them: drawing while the bus sends them neither changes
   // what goes out nor gets recorded as sent, so the new value goes out next time.
   c.put(2, 20, 'A' - '@', 14);
   n = c.diff(spans, 2000);
   assert(n == 1 && spans[0].data[0] == 1);
   c.put(2, 20, 'B' - '@', 14);
   assert(spans[0].data[0] == 1);
   c.sent(spans, n);
   n = c.diff(spans, 2000);
   assert(n == 1 && spans[0].addr == 0x0400 + 20 * 40 + 2 && spans[0].data[0] == 2);
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // Every cell of both planes changed at once fits the stage.
   c.clear(3);
   for (uint8_t row = 0; row < 25; row++)
      for (uint8_t col = 0; col < 40; col++) c.put(col, row, (uint8_t)(row + col), 7);
   n = c.diff(spans, 2000);
   size_t bytes = 0;
   for (size_t i = 0; i < n; i++) bytes += spans[i].len;
   assert(n == 50 && bytes == 2000 && spans[49].data + 40 == stage + 2000);
   c.sent(spans, n);
   assert(c.diff(spans, 2000) == 0);

   // clear() is a change like any other.
   c.clear(0);
   assert(c.diff(spans, 2000) > 0);

   puts("PASS: canvas diff, gaps, rows, caps, text, bars and invalidation");
   return 0;
}
