// SPDX-License-Identifier: MIT
// Silence (host/SidSilence.h): heard and audible frames from a tune's writes, the checks inside a
// frame that has no writes, sample players, and each chip on its own volume.
// Build: c++ -std=gnu++17 -I host tests/silence_test.cpp host/SidSilence.cpp host/SidSynth.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "SidSilence.h"

enum : uint32_t { Frame = 19656 };   // a PAL frame's cycles
enum : uint8_t { Both = SidSilence::Heard | SidSilence::Audible };

// Voice 1 of the chip at `base`: its frequency, an envelope that holds at 15, the chip's volume,
// then the control register.
static void note(SidSilence &s, uint16_t base, uint32_t at, uint8_t control, uint16_t freq = 0x1000, uint8_t volume = 15,
                 uint8_t sr = 0xF0)
{
   s.write((uint16_t)(base + 0x00), (uint8_t)freq, at);
   s.write((uint16_t)(base + 0x01), (uint8_t)(freq >> 8), at);
   s.write((uint16_t)(base + 0x05), 0x00, at);
   s.write((uint16_t)(base + 0x06), sr, at);
   s.write((uint16_t)(base + 0x18), volume, at);
   s.write((uint16_t)(base + 0x04), control, at);
}

// The flags of one frame, frame 1, in which voice 1 of SID 1 starts with these values.
static uint8_t one(uint8_t control, uint16_t freq = 0x1000, uint8_t volume = 15)
{
   SidSilence s;
   s.reset(0, 0, 0);
   assert(s.endFrame(Frame) == 0);
   note(s, 0xD400, Frame + 100, control, freq, volume);
   return s.endFrame(2 * Frame);
}

int main()
{
   // Rule A: a gate is heard; it is audible only with a waveform, no test bit, a frequency and a
   // volume.
   assert(one(0x11) == Both);
   assert(one(0x41) == Both);
   assert(one(0x01) == SidSilence::Heard);
   assert(one(0x19) == SidSilence::Heard);
   assert(one(0x11, 0) == SidSilence::Heard);
   assert(one(0x11, 0x1000, 0) == SidSilence::Heard);
   assert(one(0x10) == 0);   // a waveform with no gate has no envelope
   assert(one(0x11, 0x0080) == Both);   // a frequency in its low byte alone

   // A reset forgets the frequencies: a gate with none written since is heard, not audible.
   {
      SidSilence s;
      s.reset(0, 0, 0);
      note(s, 0xD400, 100, 0x11);
      s.reset(Frame, 0, 0);
      s.write(0xD418, 15, Frame + 100);
      s.write(0xD404, 0x11, Frame + 100);
      assert(s.endFrame(2 * Frame) == SidSilence::Heard);
   }

   // A gate set in a frame's last cycles is heard once its attack starts: the frame's end is checked.
   {
      SidSilence s;
      s.reset(0, 0, 0);
      note(s, 0xD400, Frame - 40, 0x11);
      assert(s.endFrame(Frame) == Both);
   }

   // A release that ends inside a frame with no writes: the frame is heard (the checks every
   // 1,024 cycles saw the envelope), the next one is not. The release's end comes from a model.
   {
      SidSynth ref;
      ref.reset(0, 7);
      const uint32_t off = 3 * Frame - 200;
      ref.write(0x05, 0x00, 0);
      ref.write(0x06, 0xF1, 0);   // release rate 1, about 24 ms
      ref.write(0x04, 0x11, 0);
      ref.write(0x04, 0x10, off);
      uint32_t done = off;
      while (ref.level(0, done)) done++;
      assert(done > 4 * Frame + 2048 && done < 5 * Frame);   // inside frame 4, past its first checks

      SidSilence s;
      s.reset(0, 0, 0);
      note(s, 0xD400, 0, 0x11, 0x1000, 15, 0xF1);
      assert(s.endFrame(Frame) == Both && s.endFrame(2 * Frame) == Both && s.endFrame(3 * Frame - 300) == Both);
      s.write(0xD404, 0x10, off);
      assert(s.endFrame(4 * Frame) == Both);   // releasing: still audible
      assert(s.endFrame(5 * Frame) == Both);   // the release ends in this frame, at `done`
      assert(s.endFrame(6 * Frame) == 0);
   }

   // A sample player: four changes of the volume in a frame are sound with no envelope; three are
   // not, and a write that leaves the volume as it was is no change.
   {
      SidSilence s;
      s.reset(0, 0, 0);
      for (uint8_t v = 1; v <= 4; v++) s.write(0xD418, v, 1000u * v);
      assert(s.endFrame(Frame) == Both);
      for (uint8_t v = 5; v <= 7; v++) s.write(0xD418, v, Frame + 1000u * v);
      assert(s.endFrame(2 * Frame) == 0);
      for (uint8_t i = 0; i < 8; i++) s.write(0xD418, 7, 2 * Frame + 1000u * i);
      assert(s.endFrame(3 * Frame) == 0);
      // A fast one: 256 changes in a frame are samples too, however the changes are counted.
      for (uint32_t i = 0; i < 256; i++) s.write(0xD418, (uint8_t)(i & 1 ? 7 : 6), 3 * Frame + 70 * i);
      assert(s.endFrame(4 * Frame) == Both);
   }

   // The header's second and third chips, at $DE00 and $DF00: heard only when the header names them;
   // and each plays at its own volume, not SID 1's.
   {
      SidSilence s;
      s.reset(0, 0, 0);
      note(s, 0xDE00, 100, 0x11);
      assert(s.endFrame(Frame) == 0);
      s.reset(0, 0xDE00, 0);
      note(s, 0xDE00, 100, 0x11);
      assert(s.endFrame(Frame) == Both);
      s.reset(0, 0xD420, 0);
      s.write(0xD418, 15, 50);
      note(s, 0xD420, 100, 0x11, 0x1000, 0);
      assert(s.endFrame(Frame) == SidSilence::Heard);
      s.reset(0, 0xD420, 0);
      note(s, 0xD420, 100, 0x11);
      s.write(0xD418, 0, 200);
      assert(s.endFrame(Frame) == Both);
      s.reset(0, 0, 0);
      note(s, 0xDF00, 100, 0x11);
      assert(s.endFrame(Frame) == 0);
      s.reset(0, 0xDE00, 0xDF00);
      note(s, 0xDF00, 100, 0x11);
      assert(s.endFrame(Frame) == Both);
   }

   // SID 1 at a mirror, $D500.
   {
      SidSilence s;
      s.reset(0, 0, 0);
      note(s, 0xD500, 100, 0x11);
      assert(s.endFrame(Frame) == Both);
   }

   puts("PASS: silence");
   return 0;
}
