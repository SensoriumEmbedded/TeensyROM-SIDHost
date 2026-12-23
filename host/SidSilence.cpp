// SPDX-License-Identifier: MIT
// See SidSilence.h.
#include "SidSilence.h"
// Thread-mode work after each played frame: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM void SidSilence::reset(uint32_t cycle, uint16_t sid2, uint16_t sid3)
{
   for (Chip &c : chip_)
   {
      c.synth.reset(cycle, 7);
      c.synth.noiseHeld = 7;   // nothing here reads the waveforms
      c.volume = 0;
   }
   sid2_ = sid2;
   sid3_ = sid3;
   chips_ = (uint8_t)(1 | (sid2 ? 2 : 0) | (sid3 ? 4 : 0));
   flags_ = changes_ = 0;
   checkAt_ = cycle + CheckCycles;
}

FLASHMEM void SidSilence::check(uint32_t cycle)
{
   for (uint8_t c = 0; c < 3; c++)
   {
      if (!(chips_ & (1 << c))) continue;
      Chip &chip = chip_[c];
      for (uint8_t v = 0; v < 3; v++)
      {
         if (!chip.synth.level(v, cycle)) continue;
         flags_ |= Heard;
         const SidSynth::Voice &x = chip.synth.voice[v];
         if (chip.volume && (x.control & 0xF0) && !(x.control & SidSynth::Test) && x.freq) { flags_ |= Audible; return; }
      }
   }
}

FLASHMEM void SidSilence::checkTo(uint32_t cycle)
{
   for (; flags_ != (Heard | Audible) && (int32_t)(cycle - checkAt_) >= 0; checkAt_ += CheckCycles) check(checkAt_);
}

FLASHMEM void SidSilence::write(uint16_t addr, uint8_t value, uint32_t cycle)
{
   uint8_t c;
   if (sid2_ && (addr & 0xFFE0) == sid2_) c = 1;
   else if (sid3_ && (addr & 0xFFE0) == sid3_) c = 2;
   else if ((addr & 0xFC00) == 0xD400) c = 0;
   else return;
   checkTo(cycle);
   Chip &chip = chip_[c];
   const uint8_t reg = addr & 0x1F;
   if (reg == 0x18)
   {
      if ((value & 15) != chip.volume) changes_++;
      chip.volume = value & 15;
   }
   else chip.synth.write(reg, value, cycle);
   if (flags_ != (Heard | Audible)) check(cycle);
}

FLASHMEM uint8_t SidSilence::endFrame(uint32_t cycle)
{
   checkTo(cycle);
   if (flags_ != (Heard | Audible)) check(cycle);
   const uint8_t flags = changes_ >= DigiChanges ? (uint8_t)(Heard | Audible) : flags_;
   flags_ = changes_ = 0;
   checkAt_ = cycle + CheckCycles;
   return flags;
}
