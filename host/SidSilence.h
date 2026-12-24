// SPDX-License-Identifier: MIT
//
// Whether a song sounds, frame by frame, judged from the tune's own writes (so a muted voice still
// counts) on every chip it writes. A frame is heard when any envelope is above 0 in it, and audible
// when a voice also has a waveform, no test bit and a frequency, on a chip whose volume is above 0:
// a held gate at frequency 0 or volume 0 is heard but not audible. A frame that changes a chip's
// volume DigiChanges times or more plays samples, and is both. The checks run after each write and
// every CheckCycles cycles of the frame, as the HVSC scan that set the song-end rules ran them,
// until the frame is known to be both.
//
// Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>
#include "SidSynth.h"

class SidSilence
{
public:
   enum : uint8_t { Heard = 1, Audible = 2 };
   enum : uint8_t { DigiChanges = 4 };
   enum : uint32_t { CheckCycles = 1024 };

   // A song starts at `cycle`; sid2 and sid3 are the header's extra chips, 0 for none. sid1, if
   // given, is the caller's model of SID 1, fed the same SID 1 writes: its envelopes are read in
   // place of keeping a second copy. The caller then calls before(cycle) ahead of writing or
   // running that model at `cycle`, and endFrame ahead of running it to the frame's end, since
   // the checks due before then read the model as it stood.
   void reset(uint32_t cycle, uint16_t sid2, uint16_t sid3, const SidSynth *sid1 = nullptr);
   // The checks due up to `cycle`.
   void before(uint32_t cycle) { if (flags_ != (Heard | Audible) && (int32_t)(cycle - checkAt_) >= 0) checkTo(cycle); }
   // One of the tune's writes, in order: SID 1 at $D400-$D7FF, or a header's second or third chip.
   // With sid1 given, a SID 1 write comes after the model has it.
   void write(uint16_t addr, uint8_t value, uint32_t cycle);
   // With sid1 given, the same for a write the caller has found to be SID 1's register reg, after
   // before(cycle) and the model's write: it needs no decoding.
   void writeSid1(uint8_t reg, uint8_t value, uint32_t cycle)
   {
      if (reg == 0x18) volume(chip_[0], value);
      if (flags_ != (Heard | Audible)) check(cycle);
   }
   // The frame that ends at `cycle`, the next one's start: Heard and Audible as it showed them.
   uint8_t endFrame(uint32_t cycle);

private:
   // The synth keeps the envelopes; the frequencies are kept here, so its oscillators stay still.
   struct Chip { SidSynth synth; uint16_t freq[3]; uint8_t volume; };
   Chip chip_[3];
   const SidSynth *sid1_;
   uint16_t sid2_, sid3_;
   uint8_t chips_;      // bit c: chip c is in use
   uint8_t flags_, changes_;
   uint32_t checkAt_;   // the next check in the frame
   void checkTo(uint32_t cycle);
   void check(uint32_t cycle);
   void volume(Chip &chip, uint8_t value)
   {
      // Samples: the frame is both, and needs no more checks.
      if ((value & 15) != chip.volume && ++changes_ >= DigiChanges) flags_ = Heard | Audible;
      chip.volume = value & 15;
   }
};
