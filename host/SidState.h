// SPDX-License-Identifier: MIT
//
// SID 1's registers as the tune has played them, for the visuals. The host feeds it each
// frame's writes once the player has put them on the bus, not when the emulator makes them:
// the emulator runs up to two frames ahead, and a visual drawn from its frames would lead
// the sound by that much. The chip's registers are write-only, so this copy is all a visual
// can know of them. Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>

struct SidState
{
   enum : uint8_t { Regs = 25, Never = 255 };
   enum : uint8_t { Gate = 0x01, Sync = 0x02, Ring = 0x04, Test = 0x08, Tri = 0x10, Saw = 0x20, Pulse = 0x40, Noise = 0x80 };

   uint8_t regs[Regs];
   uint8_t age[Regs];      // frames since the one that last wrote the register (0: the latest); Never before its first write
   uint32_t frames;        // frames played since reset
   uint16_t sid2, sid3;    // the header's extra chips, which sit in SID 1's mirror range: not SID 1
   uint8_t muted = 0;      // bit v: voice v is silent on the chip from the next frame (SidMute.h); reset leaves it

   void reset(uint16_t extra2, uint16_t extra3);
   // One write as the player put it on the bus: SID 1 at $D400 or any of its mirrors up to
   // $D7FF. The read-only registers and other chips are not SID 1's to keep.
   void write(uint16_t addr, uint8_t value);
   // The SID 1 register `addr` writes, as write() takes it, or -1 if it is not one.
   int8_t sid1Reg(uint16_t addr) const;
   // A frame begins: every register ages a frame. Call it before the frame's writes.
   void newFrame();

   // Voice v, 0-2.
   uint16_t freq(uint8_t v) const { return (uint16_t)(regs[v * 7] | regs[v * 7 + 1] << 8); }
   uint16_t pulse(uint8_t v) const { return (uint16_t)((regs[v * 7 + 2] | regs[v * 7 + 3] << 8) & 0x0FFF); }
   uint8_t control(uint8_t v) const { return regs[v * 7 + 4]; }
   uint8_t attackDecay(uint8_t v) const { return regs[v * 7 + 5]; }
   uint8_t sustainRelease(uint8_t v) const { return regs[v * 7 + 6]; }
   bool gate(uint8_t v) const { return control(v) & Gate; }

   uint16_t cutoff() const { return (uint16_t)((regs[0x15] & 7) | regs[0x16] << 3); }   // 11 bits
   uint8_t resonance() const { return regs[0x17] >> 4; }
   uint8_t filtered() const { return regs[0x17] & 0x0F; }    // bit v: voice v through the filter; bit 3: external input
   uint8_t mode() const { return regs[0x18] & 0xF0; }        // $10 low, $20 band, $40 high pass; $80 voice 3 off
   uint8_t volume() const { return regs[0x18] & 0x0F; }
};
