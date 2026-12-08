// SPDX-License-Identifier: MIT
// See SidFilter.h.
#include "SidFilter.h"
// Thread-mode work: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

namespace
{
   constexpr float Pi = 3.14159265f;
   constexpr float CutoffMinHz = 30, CutoffMaxHz = 12000;

   // sin(x) for 0 <= x <= pi / 2, to about 1e-4.
   FLASHMEM float sinApprox(float x)
   {
      const float x2 = x * x;
      return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42)));
   }
}

FLASHMEM void SidFilter::set(uint16_t cutoff, uint8_t resonance, float rateHz)
{
   const float hz = CutoffMinHz + cutoff * ((CutoffMaxHz - CutoffMinHz) / 2047);
   const float limit = rateHz * 0.45f, x = Pi * (hz < limit ? hz : limit) / rateHz;
   g = sinApprox(x) / sinApprox(Pi / 2 - x);
   k = 1.4f - resonance * (0.9f / 15);
   a1 = 1 / (1 + g * (g + k));
   a2 = g * a1;
   a3 = g * a2;
}

// With no input a step multiplies the state by A = [[2 a1 - 1, -2 a2], [2 a2, 1 - 2 a3]], so a
// period from state s ends at A^period s + b, b the state now. The steady state solves
// (I - A^period) s = b. A's entries are worked out from g in double: at a cutoff far below the
// period's rate they differ from the identity's by less than a float resolves.
FLASHMEM void SidFilter::steady(uint16_t period)
{
   const double gd = g, kd = k, d = 1 + gd * (gd + kd);
   double a[4] = {(1 - gd * gd - gd * kd) / d, -2 * gd / d, 2 * gd / d, (1 + gd * kd - gd * gd) / d};
   double m[4] = {1, 0, 0, 1};
   for (uint16_t n = period; n; n >>= 1)
   {
      if (n & 1)
      {
         const double r[4] = {m[0] * a[0] + m[1] * a[2], m[0] * a[1] + m[1] * a[3], m[2] * a[0] + m[3] * a[2], m[2] * a[1] + m[3] * a[3]};
         for (int i = 0; i < 4; i++) m[i] = r[i];
      }
      const double r[4] = {a[0] * a[0] + a[1] * a[2], a[0] * a[1] + a[1] * a[3], a[2] * a[0] + a[3] * a[2], a[2] * a[1] + a[3] * a[3]};
      for (int i = 0; i < 4; i++) a[i] = r[i];
   }
   const double p = 1 - m[0], q = -m[1], r = -m[2], s = 1 - m[3], det = p * s - q * r;
   if (det == 0) return;
   const double b1 = ic1, b2 = ic2;
   ic1 = (float)((s * b1 - q * b2) / det);
   ic2 = (float)((p * b2 - r * b1) / det);
}
