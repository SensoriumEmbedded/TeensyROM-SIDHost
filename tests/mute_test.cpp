// SPDX-License-Identifier: MIT
// Muting SID 1's voices on the chip (host/SidMute.h): control writes masked, the tune's value
// kept for the visuals, a write of the host's where a voice is muted or unmuted, kept inside the
// frame and counted apart from the tune's, other chips untouched.
// Build: c++ -std=gnu++17 -I host tests/mute_test.cpp host/SidMute.cpp host/SidState.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "SidMute.h"

enum : uint32_t { FrameCycles = 19656 };

static SidCall calls[8];
static BusWrite writes[16];

// A frame from these writes, cut as the host cuts them, with room for `cap` writes.
static SidFrame frameOf(const SidWrite *w, uint32_t n, uint16_t cap = 16)
{
   SidFrame f{calls, writes, 8, cap, 0, 0, 0, 1000, false, 0};
   sidCutCalls(w, n, 1000, 64, 1000, f);
   return f;
}

int main()
{
   SidState sid;
   sid.reset(0xD420, 0);   // a second SID at $D420, inside SID 1's mirror range
   SidMute mute;
   mute.reset(sid);

   // Voice 2's control (pulse, ring, sync, gate), a frequency, voice 1's control, and $D42B:
   // SID 2's voice 2, not SID 1's.
   const SidWrite tune[] = {{1010, 0xD40B, 0x47}, {1014, 0xD407, 0x22}, {1018, 0xD404, 0x21}, {1500, 0xD42B, 0x81}};
   SidFrame f = frameOf(tune, 4);
   assert(f.callCount == 2 && f.writeCount == 4 && f.hostWrites == 0);

   // Nothing muted: every write as the tune made it.
   mute.apply(f, sid, FrameCycles);
   for (uint16_t i = 0; i < f.writeCount; i++) assert(f.writes[i].value == f.writes[i].played && f.writes[i].value == tune[i].value);
   assert(mute.control[1] == 0x47 && mute.control[0] == 0x21 && f.hostWrites == 0);

   // Voice 2 muted: its control write loses its waveform and gate but keeps ring and sync, the
   // tune's value stays as played, and
   // the frame ends with the host's write of the control as last written, masked.
   sid.muted = 0x02;
   f = frameOf(tune, 4);
   mute.apply(f, sid, FrameCycles);
   assert(f.writes[0].value == 0x06 && f.writes[0].played == 0x47);
   assert(f.writes[1].value == 0x22 && f.writes[2].value == 0x21 && f.writes[3].value == 0x81);
   assert(f.writeCount == 5 && f.hostWrites == 1 && f.calls[1].count == 2);
   assert(f.writes[4].addr == 0xD40B && f.writes[4].value == 0x06 && f.writes[4].played == 0x47);
   assert(f.writes[4].offset == SidMute::AfterLastWrite && f.calls[1].span == SidMute::AfterLastWrite);
   assert(mute.applied == 0x02);

   // Held: the next frame masks through a mirror, adds nothing.
   const SidWrite mirror[] = {{1100, 0xD44B, 0x15}};
   f = frameOf(mirror, 1);
   mute.apply(f, sid, FrameCycles);
   assert(f.writeCount == 1 && f.hostWrites == 0 && f.writes[0].value == 0x04 && f.writes[0].played == 0x15 && mute.control[1] == 0x15);

   // Unmuted in a frame with no writes: a call at its start writes the control back whole, gate
   // and all.
   sid.muted = 0;
   f = frameOf(nullptr, 0);
   mute.apply(f, sid, FrameCycles);
   assert(f.callCount == 1 && f.calls[0].at == 0 && f.calls[0].count == 1 && f.writeCount == 1 && f.hostWrites == 1);
   assert(f.writes[0].addr == 0xD40B && f.writes[0].value == 0x15 && mute.applied == 0);

   // No room in a full frame, or after a last call that runs to the frame's end: the write
   // waits for the next frame. Two voices then go in one frame, a store apart.
   sid.muted = 0x05;
   f = frameOf(tune, 4, 4);
   mute.apply(f, sid, FrameCycles);
   assert(f.writeCount == 4 && f.hostWrites == 0 && f.writes[2].value == 0x00 && mute.applied == 0);
   const SidWrite atEnd[] = {{1000 + FrameCycles - 3, 0xD401, 0x10}};
   f = frameOf(atEnd, 1);
   mute.apply(f, sid, FrameCycles);
   assert(f.writeCount == 1 && f.hostWrites == 0 && mute.applied == 0);
   f = frameOf(nullptr, 0);
   mute.apply(f, sid, FrameCycles);
   assert(f.writeCount == 2 && f.hostWrites == 2 && f.calls[0].span == SidMute::AfterLastWrite);
   assert(f.writes[0].addr == 0xD404 && f.writes[0].value == 0x00);
   assert(f.writes[1].addr == 0xD412 && f.writes[1].value == 0x00 && mute.applied == 0x05);

   // A new song starts with the chip at 0: muted from its first write, nothing to add.
   mute.reset(sid);
   assert(mute.applied == sid.muted && mute.control[0] == 0);
   f = frameOf(tune, 4);
   mute.apply(f, sid, FrameCycles);
   assert(f.writeCount == 4 && f.hostWrites == 0 && f.writes[2].value == 0x00);

   puts("PASS: mute");
   return 0;
}
