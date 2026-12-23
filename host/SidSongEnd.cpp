// SPDX-License-Identifier: MIT
// See SidSongEnd.h.
#include "SidSongEnd.h"
#include "SidSilence.h"
// Thread-mode work after each played frame: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

// The frames it takes for ms of the tune's time to have passed, rounded up.
FLASHMEM uint32_t SidSongEnd::framesOf(uint32_t ms) const
{
   const uint64_t perFrame = 1000ull * frameCycles_;
   return (uint32_t)(((uint64_t)ms * clockHz_ + perFrame - 1) / perFrame);
}

FLASHMEM void SidSongEnd::start(uint32_t lengthMs, uint32_t frameCycles, uint32_t clockHz)
{
   frameCycles_ = frameCycles;
   clockHz_ = clockHz;
   timed_ = lengthMs != 0;
   lengthMs_ = timed_ ? lengthMs : (uint32_t)DefaultMs;
   length_ = framesOf(lengthMs_);
   silence_ = framesOf(SilenceMs);
   wait_ = framesOf(lengthMs_ + WaitMs);
   frames_ = 0;
   heardAt_ = Never;
   quiet_ = 0;
}

FLASHMEM SidSongEnd::Action SidSongEnd::frame(uint8_t flags, Mode mode, bool lastSong)
{
   frames_++;
   const Action end = lastSong && mode == Off ? Stop : Next;
   if (heardAt_ == Never)
   {
      if (!(flags & SidSilence::Heard)) return mode == Song || frames_ < wait_ ? Play : end;
      heardAt_ = frames_ - 1;
   }
   quiet_ = (flags & SidSilence::Audible) ? 0 : quiet_ + 1;
   const bool silent = quiet_ >= silence_;
   if (mode == Song) return silent ? Restart : Play;
   if (frames_ - heardAt_ >= length_ || (silent && (!timed_ || frames_ >= length_))) return end;
   return Play;
}

FLASHMEM uint32_t SidSongEnd::clockMs() const
{
   if (heardAt_ == Never) return 0;
   return (uint32_t)((uint64_t)(frames_ - heardAt_) * frameCycles_ * 1000 / clockHz_);
}
