// SPDX-License-Identifier: MIT
//
// When a song ends, decided once per played frame from SidSilence's flags. Times are the tune's
// own, counted in its frames, so a pause stops them and a playback speed scales them.
//
// HVSC times a song from its first sound, not from the start: a BASIC tune that sets up for 99 s
// before a 52 s song has a length of 52 s. So the clock starts at the first heard frame, and:
// - A song with a length ends that long after its first sound, or, once that length counted from
//   the start has passed, after SilenceMs without an audible frame. It never ends before its length
//   from the start.
// - A song with none gets DefaultMs from its first sound, and ends after SilenceMs without an
//   audible frame at any time after it.
// - A song that makes no sound waits for one until WaitMs past its length, then ends.
// - Mode Song never ends a song: SilenceMs without an audible frame after the first sound starts
//   it again. Off stops after the last song; All goes on from the last to the first.
//
// Plain C++17: the native tests compile it too.
#pragma once
#include <stdint.h>

class SidSongEnd
{
public:
   enum Mode : uint8_t { Off, Song, All };
   enum Action : uint8_t { Play, Next, Restart, Stop };
   enum : uint32_t { DefaultMs = 180000, SilenceMs = 4000, WaitMs = 180000 };

   // A song starts: its length in milliseconds (0: none, so DefaultMs), frames of frameCycles
   // cycles on a clock of clockHz.
   void start(uint32_t lengthMs, uint32_t frameCycles, uint32_t clockHz);
   // One frame played, with SidSilence's flags for it: what happens now.
   Action frame(uint8_t flags, Mode mode, bool lastSong);

   uint32_t clockMs() const;   // since the first sound; 0 before it
   uint32_t lengthMs() const { return lengthMs_; }
   bool timed() const { return timed_; }   // the length is the song's own, not DefaultMs
   bool heard() const { return heardAt_ != Never; }

private:
   enum : uint32_t { Never = 0xFFFFFFFF };
   uint32_t frameCycles_ = 1, clockHz_ = 1, lengthMs_ = DefaultMs;   // before the first start(): a clock of 0, no division by 0
   uint32_t length_ = 0, silence_ = 0, wait_ = 0;   // in frames
   uint32_t frames_ = 0, heardAt_ = Never, quiet_ = 0;
   bool timed_ = false;
   uint32_t framesOf(uint32_t ms) const;
};
