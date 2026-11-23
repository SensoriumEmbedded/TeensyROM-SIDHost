// SPDX-License-Identifier: MIT
//
// Voices of SID 1 muted on the chip, frame by frame before a frame is queued: a muted voice's
// control register writes go out with the waveform bits and the gate cleared, sync, ring and
// test kept. Its envelope then never attacks, so it is silent on a 6581 too, whose output with no
// waveform holds a level an envelope would scale into a thump on every note. Muting lets the
// note sounding fade at the tune's release rate; unmuting writes the control whole, gate and
// all, so the voice comes back with a fresh attack rather than mid-note. Each write keeps the
// tune's value as `played`, so the visuals still show what the tune plays.
//
// A voice the tune does not write in a frame would keep sounding, or keep silent, until it
// does: a held note can last seconds. So the frame a voice is muted or unmuted in also writes
// its control register, as the tune last wrote it, masked or not, just after the frame's last
// call, and counts it in the frame's hostWrites so the visuals pass over it. A frame whose last
// call runs to its end has no room for it: the next frame tries again. Other chips, and SID 1's
// other registers, pass as they are.
//
// Which voices are muted is SidState::muted, the state the views draw from: one mask for both.
//
// Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>
#include "SidCalls.h"
#include "SidState.h"

struct SidMute
{
   enum : uint8_t { Silenced = 0xF1, AfterLastWrite = 4 };   // the waveforms and gate; the new write a store after the last
   uint8_t applied = 0;    // the mask the last frame went out with
   uint8_t control[3]{};   // each voice's control register as the tune last wrote it

   // A new song: the chip's registers are 0, so nothing needs writing to start it muted.
   void reset(const SidState &sid);
   // Mutes sid.muted's voices in f, a frame frameCycles long. `sid` also tells SID 1's registers
   // from other chips' (SidState::sid1Reg).
   void apply(SidFrame &f, const SidState &sid, uint32_t frameCycles);

private:
   static bool append(SidFrame &f, uint32_t frameCycles, uint16_t addr, uint8_t value, uint8_t played);
};
