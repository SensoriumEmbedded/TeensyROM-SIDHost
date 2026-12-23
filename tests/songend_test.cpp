// SPDX-License-Identifier: MIT
// Song ends (host/SidSongEnd.h): each repeat mode at a song's length, a late first sound, music
// that stops before the length, the default length, a song that never sounds, Song mode's restart,
// and the clock.
// Build: c++ -std=gnu++17 -I host tests/songend_test.cpp host/SidSongEnd.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <vector>
#include "SidSilence.h"
#include "SidSongEnd.h"

enum : uint32_t { PalFrame = 19656, PalHz = 985248, NtscFrame = 17095, NtscHz = 1022727 };
enum : uint8_t { Quiet = 0, Heard = SidSilence::Heard, Both = SidSilence::Heard | SidSilence::Audible };

static uint32_t framesOf(uint32_t ms, uint32_t frame = PalFrame, uint32_t hz = PalHz)
{
   return (uint32_t)(((uint64_t)ms * hz + 1000ull * frame - 1) / (1000ull * frame));
}

struct Run { uint32_t frame; SidSongEnd::Action action; };

// A song of lengthMs played frame by frame with the flags flagsAt gives for frame i (0-based), up
// to `most` frames: the frame count at the first action that is not Play.
template <typename F>
static Run play(uint32_t lengthMs, F flagsAt, SidSongEnd::Mode mode = SidSongEnd::Off, bool last = false, uint32_t most = 100000)
{
   SidSongEnd e;
   e.start(lengthMs, PalFrame, PalHz);
   for (uint32_t i = 0; i < most; i++)
   {
      const SidSongEnd::Action a = e.frame(flagsAt(i), mode, last);
      if (a != SidSongEnd::Play) return Run{i + 1, a};
   }
   return Run{0, SidSongEnd::Play};
}

int main()
{
   const uint32_t second = framesOf(1000), silence = framesOf(SidSongEnd::SilenceMs);
   assert(second == 51 && silence == 201);   // 50.12 frames a second

   // A song that sounds from its first frame ends at its length: the next song, or after the last
   // in Off, nothing more; All goes on.
   const uint32_t len = framesOf(30000);
   auto always = [](uint32_t) { return Both; };
   Run r = play(30000, always);
   assert(r.frame == len && r.action == SidSongEnd::Next);
   r = play(30000, always, SidSongEnd::Off, true);
   assert(r.frame == len && r.action == SidSongEnd::Stop);
   r = play(30000, always, SidSongEnd::All, true);
   assert(r.frame == len && r.action == SidSongEnd::Next);

   // A late first sound: the length counts from it.
   r = play(30000, [](uint32_t i) { return i < 500 ? Quiet : Both; });
   assert(r.frame == 500 + len && r.action == SidSongEnd::Next);

   // A late start whose music stops before its length from the first sound: it ends once its
   // length from the start has passed and it has been silent long enough.
   const uint32_t len12 = framesOf(12000);
   r = play(12000, [](uint32_t i) { return i >= 500 && i < 530 ? Both : Quiet; });
   assert(len12 < 530 + silence && r.frame == 530 + silence);
   // ... but never before its length from the start: silent from frame 30 of a 20 s song.
   const uint32_t len20 = framesOf(20000);
   r = play(20000, [](uint32_t i) { return i < 30 ? Both : Quiet; });
   assert(30 + silence < len20 && r.frame == len20);

   // Heard but never audible (a held gate at volume 0) is silence once heard; the length still holds.
   r = play(20000, [](uint32_t) { return Heard; });
   assert(r.frame == len20);

   // No length: three minutes from the first sound, or the silence at any time after it.
   const uint32_t def = framesOf(SidSongEnd::DefaultMs);
   r = play(0, always);
   assert(r.frame == def && r.action == SidSongEnd::Next);
   r = play(0, [](uint32_t i) { return i < 100 ? Quiet : Both; });
   assert(r.frame == 100 + def);
   r = play(0, [](uint32_t i) { return i < 30 ? Both : Quiet; });
   assert(r.frame == 30 + silence);
   r = play(0, [](uint32_t i) { return i < 30 ? Heard : Quiet; });   // a short effect only an envelope shows
   assert(r.frame == silence);
   // A silence shorter than the limit is not one.
   r = play(0, [silence](uint32_t i) { return i % (silence + 50) < silence - 1 ? Quiet : Both; }, SidSongEnd::Off, false, 3000);
   assert(r.frame == 0);

   // A song that never sounds waits for its first sound until three minutes past its length.
   auto none = [](uint32_t) { return Quiet; };
   r = play(30000, none);
   assert(r.frame == framesOf(30000 + SidSongEnd::WaitMs) && r.action == SidSongEnd::Next);
   r = play(0, none, SidSongEnd::Off, true);
   assert(r.frame == framesOf(SidSongEnd::DefaultMs + SidSongEnd::WaitMs) && r.action == SidSongEnd::Stop);
   // ... and its first sound inside the wait still starts its clock.
   r = play(30000, [len](uint32_t i) { return i < len + 1000 ? Quiet : Both; });
   assert(r.frame == 2 * len + 1000);

   // Song mode: no end at the length; silence after the first sound starts the song again; a song
   // that never sounds plays on.
   r = play(30000, always, SidSongEnd::Song, true, 3 * len);
   assert(r.frame == 0);
   r = play(30000, [](uint32_t i) { return i >= 100 && i < 130 ? Both : Quiet; }, SidSongEnd::Song);
   assert(r.frame == 130 + silence && r.action == SidSongEnd::Restart);
   r = play(30000, none, SidSongEnd::Song, false, 50000);
   assert(r.frame == 0);

   // From Song to Off past the length: the song ends at the next frame.
   {
      SidSongEnd e;
      e.start(10000, PalFrame, PalHz);
      for (uint32_t i = 0; i < 2 * framesOf(10000); i++) assert(e.frame(Both, SidSongEnd::Song, false) == SidSongEnd::Play);
      assert(e.frame(Both, SidSongEnd::Off, false) == SidSongEnd::Next);
   }

   // The clock: 0 until the first sound, then the tune's time since it; the length as given, or the
   // default when there is none.
   {
      SidSongEnd e;
      e.start(65432, PalFrame, PalHz);
      assert(e.timed() && e.lengthMs() == 65432);
      for (int i = 0; i < 100; i++) e.frame(Quiet, SidSongEnd::Off, false);
      assert(e.clockMs() == 0 && !e.heard());
      for (int i = 0; i < 51; i++) e.frame(Both, SidSongEnd::Off, false);
      assert(e.heard() && e.clockMs() == (uint32_t)(51ull * PalFrame * 1000 / PalHz));
      e.start(0, PalFrame, PalHz);
      assert(!e.timed() && e.lengthMs() == SidSongEnd::DefaultMs && e.clockMs() == 0);
   }

   // An NTSC tune's frames: 59.83 a second.
   {
      SidSongEnd e;
      e.start(10000, NtscFrame, NtscHz);
      uint32_t i = 0;
      while (e.frame(Both, SidSongEnd::Off, false) == SidSongEnd::Play) i++;
      assert(i + 1 == framesOf(10000, NtscFrame, NtscHz) && i + 1 == 599);
   }

   puts("PASS: song end");
   return 0;
}
