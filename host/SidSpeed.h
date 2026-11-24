// SPDX-License-Identifier: MIT
//
// Playback speed, kept as the menu's SID player keeps it (the core's SetSIDSpeed and
// wRegSIDSpeedChange): an adjustment in 1/256 % steps, a big step of 2 % and a small one of
// 0.25 %, linear or "log". Linear plays at 1 + p times the normal rate, as the player divides its
// timer by 1 + p; log at 1 / (1 - p), as it multiplies the timer by 1 - p. Switching between them
// starts again from the normal speed, as the player does. A speed the player would refuse (its
// timer outside 1-$FFFF for a frame's length) is refused here too, and the host stops at 4x,
// past which no emulator keeps up.
//
// Where the player retimes its interrupt, the host retimes the tune's play calls: each play call
// starts at its place in the frame scaled by 1 / speed, and so does the next frame, while
// everything inside a play call keeps its spacing, its writes and the gaps between its bursts,
// since the play routine runs at the 6510's own speed. Pitch and a routine's own timing stay as
// on a real C64, and a multi-speed tune's play calls keep their proportions. The driver's marker
// stores, where each play call returns, tell the play calls apart (SidCall::playStart, from
// sidCutCalls); a tune with none (its own interrupt) moves as one with the frame's first call.
//
// Plain C++17: the native tests compile it too.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "SidCalls.h"

struct SidSpeed
{
   enum : int16_t { Major = 2 * 256, Minor = 64, Percent = 256 };
   enum : uint32_t { Unit = 65536, MaxRate = 4 * Unit };
   enum Change : uint8_t { IncMajor, DecMajor, IncMinor, DecMinor, Default, ToggleLog };

   int16_t adjust = 0;       // in 1/256 of a percent, as the player keeps it
   bool log = false;
   uint32_t rate = Unit;     // playback speed, 16.16: Unit is the tune's own
   uint32_t inverse = Unit;  // 1 / rate, 16.16: what positions in time are multiplied by

   // A key's change, for a frame frameCycles long; false, with nothing changed, when the menu's
   // player would refuse the speed or it is past MaxRate.
   bool change(Change c, uint32_t frameCycles);
   // Sets a speed outright, as change does.
   bool set(int16_t adjust, bool log, uint32_t frameCycles);
   // cycles at this speed, rounded.
   uint32_t scaled(uint32_t cycles) const { return (uint32_t)(((uint64_t)cycles * inverse + Unit / 2) >> 16); }
   // Each call of f starts where its play call, moved, puts it: from frameAt, so calling it again
   // gives the same.
   void retime(SidFrame &f) const;
   // "102.25% Lin", as the player shows it: the rate in percent, two places.
   void text(char *out, size_t cap) const;
};
