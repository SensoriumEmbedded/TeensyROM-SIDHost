// SPDX-License-Identifier: MIT
// Pacing the emulator (sidFrameDue, host/SidCalls.h) through a silence longer than the 2^31 ARM
// cycles the player compares across. Thread mode's frame loop (StartPlayback, ServicePlayback and
// QueueFrame in SIDHost.ino) and the player's ring (SidPlayer::queue and aim in SidBus.h) are
// Arduino code, so they are modeled here, on an ARM cycle counter that wraps during the run.
// Build: c++ -std=gnu++17 -I host tests/pace_test.cpp
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "SidCalls.h"

enum : uint32_t
{
   ArmHz = 816000000, NtscHz = 1022727, FrameCycles = 17095,   // an NTSC frame
   CallAt = 100, CallCycles = 40,   // each playing frame's one call
   PlayFrames = 4,                  // frames that play before the silence, and after it
   StepArm = ArmHz / 10000,         // the rest of thread mode's loop, the visuals and the screen
};

struct Run
{
   uint32_t underruns = 0;
   uint32_t heldPlaying = 0;   // times sidFrameDue held back the frame after one that played
   uint32_t aheadMax = 0;      // the furthest ahead of the clock a frame was queued, after the first two
   int64_t resumedEarly = 0;   // how long before its time the first call after the silence played
};

// Frames [0, PlayFrames) and the PlayFrames after `silent` frames make one call each; the silent
// ones make none. emuArm is what one frame takes to emulate; paced asks sidFrameDue first.
static Run simulate(uint32_t silent, uint32_t emuArm, bool paced)
{
   const uint32_t armPerCycleQ16 = (uint32_t)(((uint64_t)ArmHz << 16) / NtscHz);
   const auto arm = [&](uint32_t cycles) { return (uint32_t)(((uint64_t)cycles * armPerCycleQ16) >> 16); };
   const uint64_t periodQ16 = (uint64_t)FrameCycles * armPerCycleQ16;   // at the tune's own speed
   const uint32_t periodArm = (uint32_t)(periodQ16 >> 16);
   const uint32_t leadArm = arm(30), soloRoomArm = (uint32_t)((uint64_t)ArmHz * 400 / NtscHz) + 3 * leadArm;
   const uint32_t resumes = PlayFrames + silent, total = resumes + PlayFrames;
   const auto calls = [&](uint32_t frame) { return frame < PlayFrames || frame >= resumes; };

   Run r;
   uint32_t now = 0xF0000000u;   // ARM_DWT_CYCCNT
   uint64_t elapsed = 0, resumedAt = 0;   // ARM cycles since the start, which do not wrap

   // The player's ring. A frame with no call is passed over as soon as it is aimed at.
   struct Slot { uint32_t frame, base; } ring[2]{};
   uint8_t head = 0, count = 0, nextCall = 0;
   bool haveNext = false;
   uint32_t nextDue = 0, framesDone = 0;
   const auto aim = [&] {
      while (count)
      {
         if (nextCall < (calls(ring[head].frame) ? 1 : 0))
         {
            nextDue = ring[head].base + arm(CallAt);
            haveNext = true;
            return;
         }
         head ^= 1;
         count--;
         nextCall = 0;
         framesDone++;
      }
      haveNext = false;
   };
   // dt goes by in thread mode; the bus snoop plays each call on time and aims at the next once
   // it is done.
   const auto pass = [&](uint32_t dt) {
      const uint32_t until = now + dt;
      while (haveNext && (int32_t)(nextDue + arm(CallCycles) - until) <= 0)
      {
         if (ring[head].frame == resumes) resumedAt = elapsed + (int32_t)(nextDue - now);
         nextCall++;
         aim();
      }
      now = until;
      elapsed += dt;
   };

   // Thread mode: the frame pair and the time the next frame is due.
   uint64_t nextBaseQ16 = 0;
   uint32_t emulated = 0, released = 0, ready = 0;
   bool lastPlayed = false;   // the frame released last made a call
   const auto emulate = [&] {
      pass(emuArm);
      ready++;
      return emulated++;
   };
   const auto queueFrame = [&](uint32_t frame) {
      uint32_t base = (uint32_t)(nextBaseQ16 >> 16);
      const uint32_t asked = base;
      const int32_t ahead = (int32_t)(base + (calls(frame) ? arm(CallAt) : 0) - now);
      const int32_t need = (int32_t)(haveNext ? 2 * leadArm : soloRoomArm);
      if (ahead < need) base += (uint32_t)(need - ahead);
      if (frame >= 2 && (int32_t)(base - now) > (int32_t)r.aheadMax) r.aheadMax = base - now;
      ring[(head + count) & 1] = Slot{frame, base};
      count++;
      if (!haveNext) aim();
      if (base != asked)
      {
         r.underruns++;
         nextBaseQ16 = (uint64_t)base << 16;
      }
      nextBaseQ16 += periodQ16;
   };

   const uint32_t first = emulate(), second = emulate();
   const uint32_t startLead = ArmHz / 1000 * 20;   // StartLeadmS
   const uint64_t started = elapsed + startLead;
   nextBaseQ16 = (uint64_t)(now + startLead) << 16;
   queueFrame(first);
   queueFrame(second);
   for (uint32_t loops = 0; framesDone < total; loops++)
   {
      assert(loops < 10000000);
      for (; released != framesDone; released++)
      {
         ready--;
         lastPlayed = calls(released);
      }
      if (ready < 2 && emulated < total)
      {
         if (!paced || sidFrameDue((uint32_t)(nextBaseQ16 >> 16), now, periodArm))
         {
            queueFrame(emulate());
            continue;
         }
         if (lastPlayed) r.heldPlaying++;
      }
      pass(StepArm);
   }
   r.resumedEarly = (int64_t)(started + ((resumes * periodQ16) >> 16) + arm(CallAt) - resumedAt);
   return r;
}

int main()
{
   const uint32_t periodArm = (uint32_t)((uint64_t)ArmHz * FrameCycles / NtscHz);
   const uint32_t silent = 1200;   // 20 seconds: more than seven times 2^31 ARM cycles

   // However fast the emulator, a silence plays its full length on time, no frame is queued
   // further ahead than a pair that plays, and nothing that plays waits for the pacing.
   const uint32_t emuMs[] = {1, 9, 15};
   for (const uint32_t ms : emuMs)
   {
      const Run r = simulate(silent, ArmHz / 1000 * ms, true);
      assert(r.underruns == 0);
      assert(r.resumedEarly == 0);
      assert(r.heldPlaying == 0);
      assert(r.aheadMax < 2 * periodArm);
   }

   // Without it, as Sonata_BASIC showed on the bench (9 ms a frame): each time the frames' times
   // got 2^31 cycles ahead the player took the next for late, and the silence played short.
   const Run unpaced = simulate(silent, ArmHz / 1000 * 9, false);
   assert(unpaced.underruns > 0);
   assert(unpaced.resumedEarly > (int64_t)ArmHz * 2);

   // An emulator slower than real time still counts its frames late, and the silence plays long.
   const Run slow = simulate(silent, periodArm * 3 / 2, true);
   assert(slow.underruns > silent / 2);
   assert(slow.resumedEarly < 0);

   puts("PASS: pace");
   return 0;
}
