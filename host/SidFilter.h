// SPDX-License-Identifier: MIT
//
// The SID's filter as the visuals model it: a state-variable filter in its trapezoidal (zero-delay
// feedback) form, stable at any cutoff below half the sample rate, where the simpler Chamberlin
// form is not. Its cutoff is linear in the register, as on an 8580; a 6581's curve differs from
// chip to chip. The resonance register sets the damping from 1.4 down to 0.5, so it rings mildly.
//
// Plain C++17 without libm (whose tables would land in RAM1 on the Teensy): the native tests
// compile it too.
#pragma once
#include <stdint.h>

struct SidFilter
{
   enum : uint8_t { Lp = 0x10, Bp = 0x20, Hp = 0x40, Pass = Lp | Bp | Hp };   // $D418's pass bits

   float g = 0, k = 1.4f, a1 = 0, a2 = 0, a3 = 0;   // the cutoff's gain, damping and the step's gains
   float ic1 = 0, ic2 = 0;                          // the state

   // The coefficients for an 11-bit cutoff and a 4-bit resonance, at rateHz samples a second. A
   // cutoff at or above 0.45 of the rate is held there, where the gain is still finite.
   void set(uint16_t cutoff, uint8_t resonance, float rateHz);
   // One sample in, the outputs `mode`'s pass bits choose out, summed.
   float step(float in, uint8_t mode)
   {
      const float v3 = in - ic2, band = a1 * ic1 + a2 * v3, low = ic2 + a2 * ic1 + a3 * v3;
      ic1 = 2 * band - ic1;
      ic2 = 2 * low - ic2;
      const float high = in - k * band - low;
      return ((mode & Lp) ? low : 0) + ((mode & Bp) ? band : 0) + ((mode & Hp) ? high : 0);
   }
   // For an input that repeats every `period` samples, with the state as one period of it from
   // zero left it: the state that one period of it returns to, so what follows is as if the input
   // had always played.
   void steady(uint16_t period);
};
