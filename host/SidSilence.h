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

   // A song starts at `cycle`; sid2 and sid3 are the header's extra chips, 0 for none.
   void reset(uint32_t cycle, uint16_t sid2, uint16_t sid3);
   // One of the tune's writes, in order: SID 1 at $D400-$D7FF, or a header's second or third chip.
   void write(uint16_t addr, uint8_t value, uint32_t cycle);
   // The frame that ends at `cycle`, the next one's start: Heard and Audible as it showed them.
   uint8_t endFrame(uint32_t cycle);

private:
   // The synth keeps the envelopes; the frequencies are kept here, so its oscillators stay still.
   struct Chip { SidSynth synth; uint16_t freq[3]; uint8_t volume; };
   Chip chip_[3];
   uint16_t sid2_, sid3_;
   uint8_t chips_;      // bit c: chip c is in use
   uint8_t flags_, changes_;
   uint32_t checkAt_;   // the next check in the frame
   void checkTo(uint32_t cycle);
   void check(uint32_t cycle);
};
