// SPDX-License-Identifier: MIT
// See SidNotes.h.
#include "SidNotes.h"
// Thread-mode: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

// Stepped by the semitone ratio rather than pow(), which would bring the maths library's tables
// into RAM1 on the Teensy.
FLASHMEM void SidNotes::build(uint32_t clockHz)
{
   const double semitone = 1.0594630943592953;     // 2^(1/12)
   const double quarter = 0.97153194115360586;     // 2^(-1/24): halfway, on a log scale, to the note below
   double hz = 440.0 * quarter;                    // note 69's lower bound
   for (uint8_t n = 69; n > 0; n--) hz /= semitone;
   for (uint8_t n = 0; n < Notes; n++, hz *= semitone)
   {
      const double reg = hz * 16777216.0 / clockHz;
      bound[n] = reg >= 65535.0 ? 65535 : (uint16_t)(reg + 0.5);
   }
}

FLASHMEM uint8_t SidNotes::note(uint16_t freq) const
{
   if (freq < bound[1]) return 0;
   uint8_t lo = 1, hi = Notes - 1;   // bound[lo] <= freq throughout
   while (lo < hi)
   {
      const uint8_t mid = (uint8_t)((lo + hi + 1) / 2);
      if (bound[mid] <= freq && bound[mid] != 65535) lo = mid;   // 65535: beyond the register's reach
      else hi = mid - 1;
   }
   return lo;
}

FLASHMEM void SidNotes::name(uint8_t note, char out[4])
{
   static const char letters[] = "CCDDEFFGGAAB";
   static const char sharps[] = "-#-#--#-#-#-";
   const uint8_t pitch = note % 12;
   out[0] = letters[pitch];
   out[1] = sharps[pitch];
   out[2] = note >= 12 ? (char)('0' + (note / 12 - 1) % 10) : '-';
   out[3] = 0;
}
