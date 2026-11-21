// SPDX-License-Identifier: MIT
//
// A SID frequency register as the note it sounds, for the visuals. The pitch is the register
// times the clock of the chip that plays it, over 2^24: the real machine's clock, not the
// tune's, since a PAL tune on an NTSC machine sounds sharp and the visuals show what sounds.
// Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>

struct SidNotes
{
   enum : uint8_t { Notes = 128 };   // MIDI numbering: 60 is middle C, 69 the A at 440 Hz

   // bound[n]: the lowest register value that is nearer note n than note n - 1, 65535 at most.
   uint16_t bound[Notes];

   void build(uint32_t clockHz);
   // The note nearest the register's pitch; 0 for anything at or below note 0.
   uint8_t note(uint16_t freq) const;
   // "C-4", "C#4": three characters and a terminator. Notes below C0 have no octave digit.
   static void name(uint8_t note, char out[4]);
};
