// SPDX-License-Identifier: MIT
// SID 1's register copy for the visuals (host/SidState.h).
// Build: c++ -std=gnu++17 -I host tests/state_test.cpp host/SidState.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "SidState.h"

int main()
{
   SidState s;
   s.reset(0, 0);
   assert(s.frames == 0 && s.regs[0] == 0 && s.age[0] == SidState::Never);

   // Voice 1's frequency, pulse width and control, in the first frame; the next ages them.
   s.newFrame();
   s.write(0xD400, 0x34);
   s.write(0xD401, 0x12);
   s.write(0xD402, 0xFF);
   s.write(0xD403, 0xF8);   // only the low nibble of the high byte is pulse width
   s.write(0xD404, SidState::Pulse | SidState::Gate);
   assert(s.freq(0) == 0x1234 && s.pulse(0) == 0x08FF && s.gate(0));
   assert(s.age[0] == 0 && s.age[7] == SidState::Never);
   s.newFrame();
   assert(s.age[0] == 1 && s.frames == 2 && s.age[7] == SidState::Never);

   // Voice 3 and the filter registers, through a mirror.
   s.write(0xD60E + 0x20, 0x00);   // $D62E: a mirror of $D40E
   s.write(0xD40F, 0x40);
   s.write(0xD415, 0x07);
   s.write(0xD416, 0xFF);
   s.write(0xD417, 0xA5);
   s.write(0xD418, 0x1F);
   assert(s.freq(2) == 0x4000 && s.age[0x0E] == 0);
   assert(s.cutoff() == 0x7FF && s.resonance() == 0xA && s.filtered() == 0x5 && s.mode() == 0x10 && s.volume() == 0xF);

   // Read-only registers, other address ranges and the header's extra chips are not SID 1.
   s.write(0xD419, 0x55);
   s.write(0xD800, 0x55);
   s.write(0xD3FF, 0x55);
   SidState two;
   two.reset(0xD420, 0xDE00);
   two.write(0xD420, 0x99);   // SID 2, though it sits where SID 1 has a mirror
   two.write(0xD440, 0x77);   // a mirror of SID 1
   two.write(0xDE00, 0x55);
   assert(two.regs[0] == 0x77 && two.age[0] == 0);
   // The register a write reaches, as the scope's model is fed: the same rules.
   assert(two.sid1Reg(0xD440) == 0 && two.sid1Reg(0xD458) == 0x18 && two.sid1Reg(0xD420) == -1);
   assert(two.sid1Reg(0xD419) == -1 && two.sid1Reg(0xDE00) == -1 && s.sid1Reg(0xD7F2) == 0x12);

   // Ages stop short of Never, so a register written once never reads as unwritten.
   for (int i = 0; i < 400; i++) s.newFrame();
   assert(s.age[0] == SidState::Never - 1 && s.age[7] == SidState::Never);

   puts("PASS: SID state writes, mirrors, extra chips, ages and decoding");
   return 0;
}
