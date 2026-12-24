// SPDX-License-Identifier: MIT
// Silence (host/SidSilence.h): heard and audible frames from a tune's writes, the checks inside a
// frame that has no writes, sample players, each chip on its own volume, and SID 1 read from the
// caller's model as the host feeds it.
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

   // SID 1 read from the caller's model gives the flags the detector's own copy gives, frame by
   // frame, however far the model runs between writes (the spectrum samples it every 45 cycles):
   // random writes over 3,000 frames, with releases and attacks that end between them, and every
   // 300 frames 100 in which gates only close. Reading the model leaves it as a second one fed
   // alike shows it.
   {
      uint32_t seed = 12345;
      auto rnd = [&seed](uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; };
      static SidSilence own, shared, decoded;   // decoded: SID 1's writes through write(), not writeSid1()
      static SidSynth model, ref;
      own.reset(0, 0xDE00, 0);
      model.reset(0);
      ref.reset(0);
      shared.reset(0, 0xDE00, 0, &model);
      decoded.reset(0, 0xDE00, 0, &model);
      auto run = [&](uint32_t to)
      {
         model.run(to);
         ref.run(to);
         for (uint8_t v = 0; v < 3; v++)
            assert(model.voice[v].level == ref.voice[v].level && model.voice[v].rateCount == ref.voice[v].rateCount &&
                   model.voice[v].expCount == ref.voice[v].expCount && model.voice[v].envAt == ref.voice[v].envAt);
      };
      uint32_t seen[4] = {}, last = 0;
      for (uint32_t frame = 0; frame < 3000; frame++)
      {
         const uint32_t start = frame * Frame, end = start + Frame;
         uint32_t at = start;
         for (uint32_t n = rnd(4) ? rnd(12) : 0; n; n--)
         {
            at += 1 + rnd((end - at) / 2);
            if (at >= end) break;
            static const uint8_t Regs[] = {0x00, 0x01, 0x04, 0x04, 0x04, 0x05, 0x06, 0x18, 0x07, 0x0B, 0x0B, 0x0C, 0x0D, 0x12, 0x13, 0x02};
            const uint8_t reg = Regs[rnd(sizeof Regs)];
            uint8_t value = (uint8_t)rnd(256);
            if (reg == 0x18) value = rnd(4) ? 15 : 0;
            if (reg % 7 == 1 && reg < 0x15 && rnd(3) == 0) value = 0;
            if (frame % 300 >= 200 && reg % 7 == 4 && reg < 0x15) value &= 0xFE;
            if (frame % 300 >= 200 && reg % 7 == 6 && reg < 0x15) value &= 0xF3;
            const uint16_t addr = (uint16_t)((rnd(8) ? 0xD400 : 0xDE00) + reg);
            own.write(addr, value, at);
            shared.before(at);
            decoded.before(at);
            if (addr < 0xD800)
            {
               for (uint32_t k = rnd(4); k; k--) run(last + rnd(at - last));   // never past `at`
               model.write(reg, value, at);
               ref.write(reg, value, at);
            }
            if (addr < 0xD800) shared.writeSid1(reg, value, at);
            else shared.write(addr, value, at);
            decoded.write(addr, value, at);
            last = at;
         }
         const uint8_t a = own.endFrame(end), b = shared.endFrame(end), c = decoded.endFrame(end);
         for (uint32_t k = rnd(3); k; k--) run(last + rnd(end - last));
         run(end);
         last = end;
         assert(a == b && a == c);
         seen[a]++;
      }
      assert(seen[0] > 100 && seen[SidSilence::Heard] > 100 && seen[Both] > 100);
   }

   puts("PASS: silence");
   return 0;
}
