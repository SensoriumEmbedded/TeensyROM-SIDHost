// SPDX-License-Identifier: MIT
// See SidSilence.h.
#include "SidSilence.h"
// Thread-mode work after each played frame: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM void SidSilence::reset(uint32_t cycle, uint16_t sid2, uint16_t sid3, const SidSynth *sid1)
{
   for (Chip &c : chip_)
   {
      c.synth.reset(cycle, 7);
      c.synth.noiseHeld = 7;   // nothing here reads the waveforms
      c.volume = 0;
      c.freq[0] = c.freq[1] = c.freq[2] = 0;
   }
   sid1_ = sid1;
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
      const SidSynth *const shared = c == 0 ? sid1_ : nullptr;
      for (uint8_t v = 0; v < 3; v++)
      {
         // A level held at 0 stays there until the next gate, and once the frame is heard only a
         // voice that could be audible matters: neither needs its envelope brought up to now.
         const SidSynth::Voice &x = shared ? shared->voice[v] : chip.synth.voice[v];
         const bool audible = chip.volume && (x.control & 0xF0) && !(x.control & SidSynth::Test) && (shared ? x.freq : chip.freq[v]);
         if (x.holdZero || (!audible && (flags_ & Heard))) continue;
         if (!(shared ? shared->levelAt(v, cycle) : chip.synth.level(v, cycle))) continue;
         flags_ |= Heard;
         if (audible) { flags_ |= Audible; return; }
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
   if (reg == 0x18) volume(chip, value);
   else if (reg < 0x15 && !(c == 0 && sid1_))
   {
      // Only the frequency's being 0 counts here, and the pulse width not at all.
      uint16_t &freq = chip.freq[reg / 7];
      switch (reg % 7)
      {
         case 0: freq = (uint16_t)((freq & 0xFF00) | value); break;
         case 1: freq = (uint16_t)((freq & 0x00FF) | (value << 8)); break;
         case 2: case 3: break;
         default: chip.synth.write(reg, value, cycle); break;
      }
   }
   if (flags_ != (Heard | Audible)) check(cycle);
}

FLASHMEM uint8_t SidSilence::endFrame(uint32_t cycle)
{
   checkTo(cycle);
   if (flags_ != (Heard | Audible)) check(cycle);
   const uint8_t flags = flags_;
   flags_ = changes_ = 0;
   checkAt_ = cycle + CheckCycles;
   return flags;
}
