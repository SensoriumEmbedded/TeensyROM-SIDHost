// SPDX-License-Identifier: MIT
// Playback speed (host/SidSpeed.h): the menu player's steps, linear and log, its limits, the
// text it shows, and a frame retimed by play call, each play call keeping its own timing.
// Build: c++ -std=gnu++17 -I host tests/speed_test.cpp host/SidSpeed.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "SidSpeed.h"

enum : uint32_t { Pal = 19656 };   // a PAL frame's cycles

static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }
static double rateOf(const SidSpeed &s) { return s.rate / 65536.0; }

int main()
{
   SidSpeed s;
   char text[24];
   s.text(text, sizeof text);
   assert(strcmp(text, "100.00% Lin") == 0 && s.inverse == SidSpeed::Unit);

   // Linear: 2 % a big step, 0.25 % a small one, as the menu's player steps.
   assert(s.change(SidSpeed::IncMajor, Pal) && s.adjust == 512 && near(rateOf(s), 1.02, 1e-4));
   assert(s.change(SidSpeed::IncMinor, Pal) && s.adjust == 576 && near(rateOf(s), 1.0225, 1e-4));
   s.text(text, sizeof text);
   assert(strcmp(text, "102.25% Lin") == 0);
   assert(s.change(SidSpeed::DecMajor, Pal) && s.change(SidSpeed::DecMajor, Pal) && s.change(SidSpeed::DecMinor, Pal));
   assert(s.adjust == -512 && near(rateOf(s), 0.98, 1e-4));
   assert(s.change(SidSpeed::Default, Pal) && s.adjust == 0 && s.rate == SidSpeed::Unit);

   // Log: 1 / (1 - p), so +50 % plays twice as fast. Switching starts again from 100 %.
   s.change(SidSpeed::IncMajor, Pal);
   assert(s.change(SidSpeed::ToggleLog, Pal) && s.log && s.adjust == 0 && s.rate == SidSpeed::Unit);
   assert(s.set(50 * 256, true, Pal) && near(rateOf(s), 2.0, 1e-4));
   s.text(text, sizeof text);
   assert(strcmp(text, "200.00% Log") == 0);
   assert(s.set(-100 * 256, true, Pal) && near(rateOf(s), 0.5, 1e-4));
   assert(s.change(SidSpeed::ToggleLog, Pal) && !s.log);

   // Limits: slower than a frame's length in a 16-bit timer is refused, as the player refuses
   // it (19656 / 65535 is about 30 %); so is faster than 4x, and so is a log speed of 100 %+.
   assert(s.set(-69 * 256, false, Pal) && !s.set(-71 * 256, false, Pal) && near(rateOf(s), 0.31, 1e-3));
   assert(s.set(127 * 256, false, Pal) && near(rateOf(s), 2.27, 1e-3));
   assert(s.set(75 * 256, true, Pal) && near(rateOf(s), 4.0, 1e-3) && !s.set(76 * 256, true, Pal) && !s.set(100 * 256, true, Pal));
   const SidSpeed before = s;
   assert(!s.change(SidSpeed::IncMajor, Pal) && s.adjust == before.adjust && s.rate == before.rate);
   s.set(127 * 256, false, Pal);
   assert(!s.change(SidSpeed::IncMajor, Pal));   // past the adjustment's 16 bits

   // Two play calls in a frame, each in two bursts and returning with the driver's marker. Cut
   // as the host cuts them: the markers left out, each ending a bus call, the next call starting
   // a play call.
   enum : uint16_t { Marker = 0xDFFF };
   const SidWrite tune[] = {{100, 0xD400, 1}, {130, 0xD401, 2}, {600, 0xD404, 3}, {700, Marker, 0},
                            {10000, 0xD407, 4}, {10500, 0xD40B, 5}, {10520, Marker, 0}};
   SidCall calls[8];
   BusWrite writes[16];
   const auto cut = [&](const SidWrite *w, uint32_t n) {
      SidFrame f{calls, writes, 8, 16, 0, 0, 0, 0, false, 0};
      sidCutCalls(w, n, 0, 64, 1000, f, Marker);
      return f;
   };
   SidFrame f = cut(tune, 7);
   assert(f.callCount == 4 && f.writeCount == 5);
   for (uint16_t i = 0; i < f.writeCount; i++) assert(writes[i].addr != Marker);
   assert(calls[0].playStart && !calls[1].playStart && calls[2].playStart && !calls[3].playStart);
   assert(calls[0].count == 2 && calls[0].span == 30 && calls[1].count == 1 && calls[3].count == 1);

   // At normal speed nothing moves.
   s.set(0, false, Pal);
   s.retime(f);
   assert(calls[0].at == 100 && calls[1].at == 600 && calls[2].at == 10000 && calls[3].at == 10500);

   // Twice as fast: each play call starts at half its place, its second burst as far after its
   // first as before, the writes inside a burst as they were; frameAt keeps the tune's cycles,
   // so retiming again gives the same.
   s.set(50 * 256, true, Pal);
   s.retime(f);
   assert(calls[0].at == 50 && calls[1].at == 550 && calls[2].at == 5000 && calls[3].at == 5500);
   assert(calls[0].frameAt == 100 && calls[1].frameAt == 600 && calls[2].frameAt == 10000 && calls[3].frameAt == 10500);
   assert(writes[1].offset == 30 && calls[0].span == 30);
   s.retime(f);
   assert(calls[0].at == 50 && calls[3].at == 5500);

   // A tune with no markers (its own interrupt) moves as one with its first call.
   const SidWrite own[] = {{100, 0xD400, 1}, {600, 0xD404, 3}, {10000, 0xD407, 4}};
   SidFrame g = cut(own, 3);
   assert(g.callCount == 3 && g.calls[0].playStart && !g.calls[1].playStart && !g.calls[2].playStart);
   s.retime(g);
   assert(calls[0].at == 50 && calls[1].at == 550 && calls[2].at == 9950);

   // Play calls back to back: the next one's writes 30 cycles after the marker still start a
   // call, and a play call, of their own, and move with it.
   const SidWrite close[] = {{100, 0xD400, 1}, {110, Marker, 0}, {140, 0xD407, 2}, {150, Marker, 0}};
   SidFrame h = cut(close, 4);
   assert(h.callCount == 2 && h.writeCount == 2 && calls[0].playStart && calls[1].playStart);
   s.retime(h);
   assert(calls[0].at == 50 && calls[1].at == 70);

   // The host's own write after the last call moves with it, and stays last and counted.
   f = cut(tune, 7);
   f.writes[f.writeCount++] = BusWrite{(uint16_t)(f.calls[3].span + 4), 0xD404, 0, 0};
   f.calls[3].count++;
   f.hostWrites = 1;
   s.retime(f);
   assert(f.writeCount == 6 && f.hostWrites == 1 && writes[5].addr == 0xD404 && calls[3].at == 5500);

   // At the slowest speed a play call late in the frame, its second burst running long past the
   // frame's end, stops at the last cycle 16 bits hold.
   const SidWrite late[] = {{19000, 0xD400, 1}, {23500, 0xD401, 2}};
   SidFrame k = cut(late, 2);
   s.set(-69 * 256, false, Pal);
   s.retime(k);
   assert(calls[0].at > 60000 && calls[1].at == 0xFFFF && calls[1].frameAt == 23500);

   // Without a marker given, sidCutCalls keeps every write, as the harness's comparisons want.
   SidFrame m{calls, writes, 8, 16, 0, 0, 0, 0, false, 0};
   sidCutCalls(tune, 7, 0, 64, 1000, m);
   assert(m.writeCount == 7 && m.calls[0].playStart && !m.calls[2].playStart);

   puts("PASS: speed");
   return 0;
}
