// SPDX-License-Identifier: MIT
//
// The tune's SID writes on their bus cycles. Thread mode emulates frames into a SidFramePair
// and queues each one here with the time its first cycle is due; everything after that runs
// in this image's bus snoop, inside the PHI2 interrupt, so the emulator never delays a write:
//
//   - LeadCycles before a call is due, the snoop asks for the hold (DMA_S_StartAsynch), and
//     the interrupt's tail asserts /DMA on a safe cycle as it does for any DMA;
//   - once held, the interrupt of each bus cycle decides whether the cycle carries a write
//     (SidHold.h) and returns at once if not. Each write goes on its cycle offset with DMAByte
//     (the same bus cycle a DMA transfer makes), and after the last the hold releases /DMA on
//     phi2 falling, as the tail does for DMA_S_StartDisable. A call that follows too closely to
//     be held for on its own runs in the same hold.
//
// A write that finds BA low waits for the next cycle, and the writes after it move with it,
// as the 6510 would have stalled. Nothing in the shared DMA engine changes.
//
// The screen goes over the same bus, on the cycles the SID writes leave free: thread mode
// hands over the canvas's spans (show), and the snoop writes them only while the beam is in
// the top or bottom border, so no row changes while it is drawn. An update that one window
// does not finish (a full redraw handed over late in one) is finished in the next, so for a
// frame part of it shows; the status lines fit in one with room to spare. Each hold reads
// $D011/$D012 on its first free cycles to place the beam; between holds the position follows
// from the line period. When bytes are waiting, the window is open and no call is due soon,
// the snoop takes a short hold for the screen alone.
//
// The keyboard is scanned the same way, so no transfer of thread mode's waits for a gap between
// calls: thread mode asks (scanKeys), and the next hold drives CIA 1's columns and reads its rows
// on its free cycles, taking one of its own if no call comes first. Where a real line begins, for
// the phase lock (SidLock.h), is asked for the same way (findEdge), and found in a hold of its own:
// its reads go on until the line changes, and in a call's hold one could run into a write's cycle.

#pragma once
#include "SidCalls.h"
#include "SidCanvas.h"
#include "SidHold.h"
#include "SidKeys.h"

namespace SidPlayer
{
   // Cycles before a call's first write that the hold is asked for. The safe assert waits for a
   // read after a write, which the stub's loop makes every 11 cycles; the bench measured the hold
   // at most 13 cycles after it was asked for. Until the grant, each interrupt runs the core's
   // whole path and spins to phi2 falling; after it, a held cycle before the call costs only the
   // interrupt's entry.
   static constexpr uint32_t LeadCycles = 30;
   // No call is chained into a hold if it would end more than this long after the hold began: the
   // same bound SidFramePair's maxSpan puts on one call. So a hold lasts at most this, or a single
   // call of up to maxSpan plus its lead.
   static constexpr uint32_t ChainCycles = 1000;

   struct Slot { const SidFrame *frame; uint32_t base; };   // base: ARM cycle at which the frame's cycle 0 is due
   static Slot Ring[2];
   static volatile uint8_t Head, Count;     // the ring: the snoop takes from Head, thread mode adds
   static uint16_t NextCall;                // in Ring[Head]
   static uint32_t ArmPerCycleQ16;          // ARM cycles per emulated cycle, 16.16
   static uint32_t LeadArm, ChainArm;
   static volatile bool Holding;            // the snoop asked for the hold the bus is in or going into
   static volatile bool HoldOff;            // ask for no hold: a thread-mode transfer or a stop
   static volatile bool CallsOff;           // no calls, the screen still goes out: a pause
   static bool HoldIsCall;                  // the hold asked for is for a call, not only the screen
   // The chips the tune writes: SID 1 at $D400 (and its mirrors up to $D7FF), and the header's second
   // and third, 0 when absent. LastVolume is each one's $18 register as last written, which a pause
   // turns down and resume puts back.
   static uint16_t ChipBase[3];
   static volatile uint8_t LastVolume[3];

   static volatile uint32_t FramesDone, Calls, Writes, LateCalls;
   static volatile uint32_t Chained;        // calls run in the hold of the call before them
   static volatile uint32_t BaWaits;        // cycles writes waited for BA: up to ~40 for each badline a call runs into
   static volatile int32_t MinSlackArm;     // the least time left when a hold reached its first call: what LeadCycles buys
   static volatile uint32_t LateWrites;     // writes that landed after their cycle for want of an interrupt, not for BA

   // The hold under way: begun once granted, and the call it is making.
   static bool HoldBegun;
   static uint32_t HeldAt;
   static SidHoldCall Call;
   static SidHoldTiming HoldTiming;

   // The call at Ring[Head], NextCall, and when it is due. The snoop runs on every bus cycle, so
   // this is worked out once per call (aim) and the cycles in between only compare the clock.
   static volatile bool HaveNext;
   static volatile uint32_t NextDue;

   // The screen. A hold for the screen alone lasts at most DispHoldCycles, so the emulator gets
   // the CPU back between them, and starts only if no call is due within it and two leads.
   static constexpr uint32_t DispHoldCycles = 400;
   // The lines the beam is outside the text on, inclusive and wrapping through line 0: the text
   // is lines 51-250 (25 rows from YSCROLL 3, as the KERNAL leaves $D011). One line of margin
   // below, three above, for a beam placed up to a line late by a read late in its line.
   static constexpr uint16_t WinFirstLine = 252, WinLastLine = 47;
   static const SidSpan *DispSpans;
   static volatile uint16_t DispCount, DispIndex, DispOffset;
   static volatile bool DispPending;        // bytes of the last show() are still to go
   static uint32_t ArmPerLine, ArmPerFrame, DispHoldArm;
   // The room a hold of its own needs before the next call: its grant (two leads, since a badline
   // can hold it back), at most DispHoldCycles, then the call's lead.
   static uint32_t SoloRoomArm;
   static uint16_t LinesPerFrame;
   static volatile bool RasterKnown;
   static volatile uint32_t WinOpenArm, WinCloseArm;   // the current or next window, when RasterKnown
   static uint8_t SampleStep, SampleHi, SampleLo;      // the read of $D011, $D012, $D011 this hold
   static uint32_t SampleArm;
   static uint16_t SampleLine;              // the line those reads placed the beam on
   static volatile uint32_t DispBytes, RasterReads;
   static volatile uint32_t DispHolds;      // holds of their own that wrote the screen

   // Where a real line began, for the phase lock (SidLock.h). Thread mode asks (findEdge); the next
   // hold of its own, once it has placed the beam, reads $D012 on its cycles until two reads a bus cycle
   // apart differ. EdgeArm is the second one's phi2 falling, EdgeLow what it read, EdgeSampleLine and
   // EdgeSampleArm the hold's raster read, which says which line that is. EdgeNew until thread mode
   // takes them; nothing changes them before it asks again.
   static volatile bool EdgeWanted, EdgeNew;
   static volatile uint32_t EdgeArm, EdgeSampleArm;
   static volatile uint16_t EdgeSampleLine;
   static volatile uint8_t EdgeLow;
   static bool EdgeChain;                   // EdgePrev is this hold's last read of $D012, and none was refused since
   static uint8_t EdgePrev;
   static uint32_t EdgePrevArm;
   static uint32_t EdgeGapArm;              // a bus cycle and a half: two reads closer than this are a cycle apart

   // The keyboard (SidKeys.h): KeyMatrix holds the last scan once KeysWanted is false. A scan is
   // a write of $DC00 and a read of $DC01: every column at once, which ends it when no key is
   // down, then each column. It is made in one hold, so no column is read from another moment.
   static constexpr uint8_t KeyStepsDone = 2 + 2 * SidKeys::Columns;
   static volatile uint8_t KeyMatrix[SidKeys::Columns];
   static volatile bool KeysWanted;
   static uint8_t KeyStep;                  // the next step this hold makes; KeyStepsDone when none

   // Until WakeArm, the snoop only compares the clock: the full decision on every cycle cost the
   // emulator measurably on the bench. WakeArm is the first time a hold could be wanted
   // on what the snoop knew when it set it, so whatever brings a hold sooner (a call aimed, a
   // show, a resume, a new raster) sets it to the present. With nothing to wait for it is
   // IdleWakeArm away, which keeps the window extrapolated well inside the 2^31 the clock compares.
   static volatile uint32_t WakeArm;
   static uint32_t IdleWakeArm;

   // Quiet: between holds the snoop masks its own interrupt, the PHI2 pin's at the GPIO, since the
   // core's isrPHI2 takes about half the CPU on every bus cycle and serves nothing then: the stub
   // runs from RAM, and the beam is extrapolated. GPT2's compare unmasks it QuietEarlyCycles before
   // WakeArm, and thread mode does whenever it brings a hold sooner or holds the player off (wakeSnoop).
   // The menu button's and the reset's interrupts share the vector and are not masked.
   static constexpr uint32_t QuietMinCycles = 12;    // no mask for a wake sooner than this
   static constexpr uint32_t QuietEarlyCycles = 4;   // the timer's latency, and a cycle back before the snoop decides
   static volatile uint32_t *Phi2Gpio;      // the pin's GPIO, indexed as the Teensy core's attachInterrupt does
   static uint32_t Phi2Mask;
   static constexpr uint8_t GpioImr = 5, GpioIsr = 6;
   static bool QuietOn;                     // GPT2 counts at the rate the wake times assume
   static volatile bool QuietMasked;
   static uint32_t QuietMinArm, QuietEarlyArm, GptPerArmQ32;
   static volatile uint32_t QuietAt, QuietWakeArm;
   static volatile uint32_t QuietUnits;     // time masked, in 1,024 ARM cycles
   static volatile uint32_t MissedWakes;    // wakes the timer did not make, made late by checkWake
   static uint32_t QuietSinceMs;

   // Points at the next call to play, passing over frames that are done (or empty) and
   // counting them; leaves HaveNext false when the ring is empty. Interrupt context, or
   // thread mode with interrupts off.
   static inline void aim()
   {
      while (Count)
      {
         const Slot &s = Ring[Head];
         if (NextCall < s.frame->callCount)
         {
            NextDue = s.base + (uint32_t)(((uint64_t)s.frame->calls[NextCall].at * ArmPerCycleQ16) >> 16);
            HaveNext = true;
            return;
         }
         Head ^= 1;
         Count = Count - 1;
         NextCall = 0;
         FramesDone = FramesDone + 1;
      }
      HaveNext = false;
   }

   // The window the beam at `line`, read at `at`, is in or comes to next.
   static inline void setRaster(uint16_t line, uint32_t at)
   {
      const uint16_t lpf = LinesPerFrame, len = lpf - WinFirstLine + WinLastLine + 1;
      if (line >= lpf) return;
      if (line >= WinFirstLine || line <= WinLastLine)
      {
         WinCloseArm = at + (uint32_t)((WinLastLine + 1 + lpf - line) % lpf) * ArmPerLine;
         WinOpenArm = WinCloseArm - len * ArmPerLine;
      }
      else
      {
         WinOpenArm = at + (uint32_t)(WinFirstLine - line) * ArmPerLine;
         WinCloseArm = WinOpenArm + len * ArmPerLine;
      }
      RasterKnown = true;
   }

   static inline bool inWindow(uint32_t at)
   {
      return RasterKnown && (int32_t)(at - WinOpenArm) >= 0 && (int32_t)(at - WinCloseArm) < 0;
   }

   // One read of $D012 for the phase lock (EdgeWanted), StartCycCnt set at its phi2 falling.
   static inline void watchEdge()
   {
      const uint32_t fell = StartCycCnt;   // DMAByte moves StartCycCnt on
      uint8_t v;
      DMA_RnW = DMA_READ;
      DMA_StartAddr = 0xD012;
      const bool ok = DMAByte(&v);
      DMA_RnW = DMA_WRITE;
      if (!ok)
      {
         EdgeChain = false;
         return;
      }
      // 0 is left out: the VIC-II's wrap to line 0 is a case of its own, and line 256 reads 0 too.
      if (EdgeChain && v != EdgePrev && v != 0 && fell - EdgePrevArm < EdgeGapArm)
      {
         EdgeArm = fell;
         EdgeLow = v;
         EdgeSampleArm = SampleArm;
         EdgeSampleLine = SampleLine;
         EdgeWanted = false;
         EdgeNew = true;
         return;
      }
      EdgeChain = true;
      EdgePrev = v;
      EdgePrevArm = fell;
   }

   // A held bus cycle no SID write wants, StartCycCnt set at its phi2 falling: the next read
   // that places the beam, or the next screen byte if the beam is outside the text.
   static inline void freeCycle()
   {
      if (SampleStep < 3)
      {
         uint8_t v;
         DMA_RnW = DMA_READ;
         DMA_StartAddr = SampleStep == 1 ? 0xD012 : 0xD011;
         const bool ok = DMAByte(&v);
         DMA_RnW = DMA_WRITE;
         if (!ok) return;
         if (SampleStep == 0) SampleHi = v;
         else if (SampleStep == 1) { SampleLo = v; SampleArm = StartCycCnt; }
         else if ((v ^ SampleHi) & 0x80) { SampleStep = 0; return; }   // line 255 became 256 between the reads
         else
         {
            SampleLine = (uint16_t)((SampleHi & 0x80) << 1 | SampleLo);
            setRaster(SampleLine, SampleArm);
            RasterReads = RasterReads + 1;
         }
         SampleStep++;
         return;
      }
      if (KeyStep < KeyStepsDone)
      {
         const bool write = !(KeyStep & 1);
         uint8_t v = KeyStep == 0 ? 0x00 : (uint8_t)~(1u << ((KeyStep - 2) >> 1));
         DMA_RnW = write ? DMA_WRITE : DMA_READ;
         DMA_StartAddr = write ? 0xDC00 : 0xDC01;
         const bool ok = DMAByte(&v);
         DMA_RnW = DMA_WRITE;
         if (!ok) return;
         if (KeyStep == 1 && v == 0xFF)
         {
            for (uint8_t c = 0; c < SidKeys::Columns; c++) KeyMatrix[c] = 0xFF;
            KeyStep = KeyStepsDone;
         }
         else if (!write && KeyStep > 1) KeyMatrix[(KeyStep - 2) >> 1] = v;
         if (KeyStep < KeyStepsDone) KeyStep++;
         if (KeyStep == KeyStepsDone) KeysWanted = false;
         return;
      }
      if (!DispPending || !inWindow(StartCycCnt))
      {
         if (EdgeWanted && !HoldIsCall) watchEdge();
         return;
      }
      const SidSpan &s = DispSpans[DispIndex];
      uint8_t v = s.data[DispOffset];
      DMA_StartAddr = s.addr + DispOffset;
      if (!DMAByte(&v)) return;
      DispBytes = DispBytes + 1;
      if (++DispOffset == s.len)
      {
         DispOffset = 0;
         if (++DispIndex == DispCount) DispPending = false;
      }
   }

   // A hold for the screen or the keyboard alone: it places the beam, scans the keys if asked,
   // then writes while the window is open, for at most DispHoldCycles. Timed by the clock, as a
   // pass can take two bus cycles (see the call loop).
   static inline void runDisplay()
   {
      const uint32_t bytesBefore = DispBytes;
      while (!GP6_Phi2(ReadGPIO6));
      const uint32_t began = ARM_DWT_CYCCNT;
      for (;;)
      {
         while (GP6_Phi2(ReadGPIO6));   // phi2 falling
         StartCycCnt = ARM_DWT_CYCCNT;
         if (StartCycCnt - began >= DispHoldArm) break;
         if (SampleStep >= 3 && KeyStep >= KeyStepsDone && !EdgeWanted && (!DispPending || !inWindow(StartCycCnt))) break;
         freeCycle();
         while (!GP6_Phi2(ReadGPIO6));
      }
      if (DispBytes != bytesBefore) DispHolds = DispHolds + 1;
   }

   static inline void wakeBy(uint32_t &wake, uint32_t at)
   {
      if ((int32_t)(at - wake) < 0) wake = at;
   }

   // Whether to ask for a hold at `now`, and for what (HoldIsCall); if not, when to ask again.
   static inline bool wantHold(uint32_t now)
   {
      const bool calls = HaveNext && !CallsOff;
      const uint32_t callAt = NextDue - LeadArm;
      if (calls && (int32_t)(now - callAt) >= 0) { HoldIsCall = true; return true; }
      uint32_t wake = calls ? callAt : now + IdleWakeArm;
      // A hold of its own must end before the call's lead begins (SoloRoomArm). Without room, the
      // keys are scanned in the call's hold, and the line edge waits for room.
      const bool room = !calls || (int32_t)(NextDue - now) > (int32_t)SoloRoomArm;
      if ((KeysWanted || EdgeWanted) && room) { HoldIsCall = false; return true; }
      if (DispPending)
      {
         if (!RasterKnown || (inWindow(now) && (int32_t)(WinCloseArm - now) > (int32_t)DispHoldArm))
         {
            if (room) { HoldIsCall = false; return true; }
         }
         else if ((int32_t)(now - WinOpenArm) < 0) wakeBy(wake, WinOpenArm);
         else wakeBy(wake, WinOpenArm + ArmPerFrame);   // too little of this window left
      }
      WakeArm = wake;
      return false;
   }

   // With interrupts off, or from quietWake: the snoop, the only other writer, cannot run while
   // the pin is masked.
   static inline void unmask(uint32_t now)
   {
      if (!QuietMasked) return;
      QuietMasked = false;
      QuietUnits = QuietUnits + ((now - QuietAt) >> 10);
      // A stale stamp makes the core's late-cycle adjust date the next cycle's start far back,
      // and it would read the bus at entry, before the address is valid.
      LastCycCnt = now;
      Phi2Gpio[GpioIsr] = Phi2Mask;   // the edges latched while masked: the next one is the first
      Phi2Gpio[GpioImr] |= Phi2Mask;
   }

   // Masks the snoop's interrupt until QuietEarlyCycles before the WakeArm wantHold just set.
   // True: isrPHI2 returns at once, as nothing reads the cartridge.
   static inline bool quiet(uint32_t now)
   {
      if (!QuietOn || (int32_t)(WakeArm - now) < (int32_t)QuietMinArm) return false;   // the snoop checked HoldOff
      const uint32_t wakeAt = WakeArm - QuietEarlyArm;
      GPT2_OCR1 = GPT2_CNT + (uint32_t)(((uint64_t)(wakeAt - now) * GptPerArmQ32) >> 32);
      QuietAt = now;
      QuietWakeArm = wakeAt;
      QuietMasked = true;
      Phi2Gpio[GpioImr] &= ~Phi2Mask;
      return true;
   }

   static FASTRUN void quietWake()
   {
      GPT2_SR = GPT_SR_OF1;
      unmask(ARM_DWT_CYCCNT);
      asm volatile("dsb");   // the flag is clear before the return, or the interrupt comes again
   }

   // After thread mode brings a hold sooner or holds the player off: the snoop runs again.
   static MASKEDRUN void wakeSnoop()
   {
      __disable_irq();
      unmask(ARM_DWT_CYCCNT);
      __enable_irq();
   }

   // Ends the hold on phi2 falling, as the core's tail does for DMA_S_StartDisable.
   static inline void release()
   {
      while (GP6_Phi2(ReadGPIO6));
      SetDMADeassert;
      DMA_State = DMA_S_DisableReady;
      WakeArm = ARM_DWT_CYCCNT;   // what the hold changed is decided on from the next cycle
      Holding = false;
   }

   // The call at Ring[Head], NextCall, becomes the hold's. first: the hold's first call, whose lead
   // is what LeadCycles bought; a chained call's is what the last one left, and it starts no sooner
   // than `after`.
   static inline void takeUpCall(bool first, uint32_t after)
   {
      const SidFrame &f = *Ring[Head].frame;
      const SidCall &c = f.calls[NextCall];
      const uint32_t now = ARM_DWT_CYCCNT;
      const int32_t slack = (int32_t)(NextDue - now);
      if (first && slack < MinSlackArm) MinSlackArm = slack;
      if (slack < 0) LateCalls = LateCalls + 1;
      sidHoldTakeUp(Call, f.writes + c.first, c.count, NextDue, first || (int32_t)(after - now) < 0 ? now : after);
   }

   // The call's writes are made. A call due sooner than LeadCycles after it could not be held for
   // in time, so it runs in this hold too, unless it would take the hold past ChainCycles or thread
   // mode wants the bus. False: the hold ends.
   static inline bool endCall()
   {
      Calls = Calls + 1;
      Writes = Writes + Call.count;
      BaWaits = BaWaits + Call.waits;
      const uint32_t ended = Call.due + (uint32_t)(((uint64_t)Call.writes[Call.count - 1].offset * ArmPerCycleQ16) >> 16);
      NextCall++;
      aim();
      bool more = HaveNext && !HoldOff && !CallsOff && (int32_t)(NextDue - ARM_DWT_CYCCNT) < (int32_t)LeadArm;
      if (more)
      {
         const uint32_t span = Ring[Head].frame->calls[NextCall].span;
         const uint32_t ends = NextDue + (uint32_t)(((uint64_t)span * ArmPerCycleQ16) >> 16);
         more = (int32_t)(ends - HeldAt) < (int32_t)ChainArm;
      }
      if (!more) return false;
      Chained = Chained + 1;
      takeUpCall(false, sidHoldAfter(Call, (int32_t)(NextDue - ended), HoldTiming));
      return true;
   }

   // Whether a held cycle no write wants has work: the beam's reads, the key scan, or screen bytes
   // while the beam is outside the text. freeCycle decides again at the falling edge.
   static inline bool freeWork(uint32_t at)
   {
      return SampleStep < 3 || KeyStep < KeyStepsDone || (DispPending && inWindow(at));
   }

   static inline void noteVolume(uint16_t a, uint8_t value)
   {
      if ((a & 0x1F) != 0x18) return;
      if (ChipBase[1] && (a & 0xFFE0) == ChipBase[1]) LastVolume[1] = value;
      else if (ChipBase[2] && (a & 0xFFE0) == ChipBase[2]) LastVolume[2] = value;
      else if ((a & 0xFC00) == 0xD400) LastVolume[0] = value;   // $D418 or a mirror of it
   }

   // A call's hold, from one PHI2 interrupt on. It waits for a falling edge only if the edge carries
   // a write, or a free cycle's work the next edge can spare (SidHold.h), and returns once an edge
   // has nothing to carry, or has gone by. A write due on the cycle after a write is reached
   // straight from DMAByte's end, a little before that edge: the write's bookkeeping waits until
   // after it, inside the next DMAByte's wait for BA.
   static inline void callCycles()
   {
      for (;;)
      {
         if (Call.next >= Call.count && !endCall())
         {
            release();
            return;
         }
         const uint32_t now = ARM_DWT_CYCCNT;
         const SidHoldStep step = sidHoldPlan(Call, now, HoldTiming);
         if (step == SidHoldNothing || (step == SidHoldFree && !freeWork(now))) return;
         // Phi2 low already: the edge went by while this interrupt waited, and DMAByte times its
         // access from the edge itself. The next interrupt takes the next one.
         if (!GP6_Phi2(ReadGPIO6)) return;
         while (GP6_Phi2(ReadGPIO6));   // phi2 falling
         uint32_t fell = ARM_DWT_CYCCNT;
         StartCycCnt = fell;
         if (step == SidHoldFree)
         {
            freeCycle();
            return;
         }
         bool late = false;
         if (!sidHoldWriteNow(Call, fell, HoldTiming, late)) return;   // the call starts on a later edge
         for (;;)
         {
            const BusWrite &w = Call.writes[Call.next];
            const bool nextToo = sidHoldNextToo(Call);
            uint8_t value = w.value;
            DMA_StartAddr = w.addr;
            if (!DMAByte(&value))
            {
               sidHoldWrote(Call, false);   // BA low: the next interrupt has time for the next cycle
               return;
            }
            const bool onTime = nextToo && GP6_Phi2(ReadGPIO6);
            if (onTime)
            {
               while (GP6_Phi2(ReadGPIO6));   // phi2 falling
               fell = ARM_DWT_CYCCNT;
               StartCycCnt = fell;
            }
            noteVolume(w.addr, value);
            if (late) LateWrites = LateWrites + 1;
            if (sidHoldWrote(Call, true)) break;
            if (!onTime) return;
            late = false;
            if (!sidHoldWriteNow(Call, fell, HoldTiming, late)) return;
         }
      }
   }

   static FASTRUN bool snoop(uint16_t, bool)
   {
      if (!Holding)
      {
         const uint32_t now = ARM_DWT_CYCCNT;
         if ((int32_t)(now - WakeArm) < 0) return false;
         if (RasterKnown && (int32_t)(now - WinCloseArm) >= 0)
         {
            const uint32_t step = ((now - WinCloseArm) / ArmPerFrame + 1) * ArmPerFrame;
            WinOpenArm += step;
            WinCloseArm += step;
         }
         // Not a wait for a time: checked again on every cycle until it clears.
         if (HoldOff || DMA_State != DMA_S_DisableReady) return false;
         if (!wantHold(now)) return quiet(now);
         DMA_State = DMA_S_StartAsynch;   // this interrupt's tail and the next ones assert /DMA
         HoldBegun = false;
         Holding = true;
         return false;
      }
      if (DMA_State != DMA_S_TransferReady) return false;
      if (!HoldBegun)
      {
         HoldBegun = true;
         HeldAt = ARM_DWT_CYCCNT;
         DMA_RnW = DMA_WRITE;
         DMA_FixC64Addr = DMA_ADDR_FIXED;
         SampleStep = 0;
         EdgeChain = false;
         KeyStep = KeysWanted ? 0 : KeyStepsDone;
         if (!HoldIsCall)
         {
            runDisplay();
            release();
            return true;
         }
         takeUpCall(true, 0);
      }
      callCycles();
      return true;
   }

   static MASKEDRUN void clockPair(uint32_t &arm, uint32_t &gpt)
   {
      __disable_irq();
      arm = ARM_DWT_CYCCNT;
      gpt = GPT2_CNT;
      __enable_irq();
   }

   // GPT2 free-running on the peripheral clock, which the Teensy core runs from the 24 MHz crystal,
   // as it does the CPU's PLL: so 24 MHz in F_CPU_ACTUAL exactly. Checked, since that is the core's
   // choice; quiet stays off if it is not so.
   static FLASHMEM void quietSetUp()
   {
      static bool done;
      if (done) return;
      done = true;
      Phi2Gpio = portOutputRegister(PHI2_PIN);
      Phi2Mask = digitalPinToBitMask(PHI2_PIN);
      CCM_CCGR0 |= CCM_CCGR0_GPT2_BUS(CCM_CCGR_ON) | CCM_CCGR0_GPT2_SERIAL(CCM_CCGR_ON);
      GPT2_CR = 0;
      GPT2_PR = 0;
      GPT2_IR = 0;
      GPT2_SR = 0x3F;
      GPT2_CR = GPT_CR_CLKSRC(1) | GPT_CR_FRR | GPT_CR_ENMOD;
      GPT2_CR |= GPT_CR_EN;
      GptPerArmQ32 = (uint32_t)(((uint64_t)24000000 << 32) / F_CPU_ACTUAL);
      uint32_t arm0, gpt0, arm1, gpt1;
      clockPair(arm0, gpt0);
      delayMicroseconds(2000);
      clockPair(arm1, gpt1);
      const uint32_t want = (uint32_t)(((uint64_t)(arm1 - arm0) * GptPerArmQ32) >> 32), got = gpt1 - gpt0;
      QuietOn = got > want - want / 1000 && got < want + want / 1000;
      GPT2_SR = 0x3F;
      GPT2_IR = GPT_IR_OF1IE;
      attachInterruptVector(IRQ_GPT2, quietWake);
      NVIC_SET_PRIORITY(IRQ_GPT2, 32);   // below the PHI2 interrupt's 16: it never delays a bus cycle
      NVIC_ENABLE_IRQ(IRQ_GPT2);
   }

   // A wake the timer should have made long since, made now and counted: never, if all is well.
   static MASKEDRUN void checkWake()
   {
      __disable_irq();
      const uint32_t now = ARM_DWT_CYCCNT;
      if (QuietMasked && (int32_t)(now - QuietWakeArm) > (int32_t)(8 * QuietEarlyArm))
      {
         MissedWakes = MissedWakes + 1;
         unmask(now);
      }
      __enable_irq();
   }

   // The share of the time since begin the snoop's interrupt was masked, in percent.
   static FLASHMEM uint32_t quietPercent()
   {
      const uint32_t ms = millis() - QuietSinceMs;
      const uint64_t us = (uint64_t)QuietUnits * 1024 / (F_CPU_ACTUAL / 1000000);
      return ms ? (uint32_t)(us / 10 / ms) : 0;
   }

   // clockHz: the emulated machine's clock, so a tune plays at its own rate on either machine.
   // sid2, sid3: the header's extra chips (sidExtraAddr), 0 when absent. realNtsc: the machine
   // the bus belongs to, whose beam the screen follows.
   static FLASHMEM void begin(uint32_t clockHz, uint16_t sid2, uint16_t sid3, bool realNtsc)
   {
      KeysWanted = false;
      KeyStep = KeyStepsDone;
      EdgeWanted = EdgeNew = EdgeChain = false;
      ChipBase[0] = 0xD400; ChipBase[1] = sid2; ChipBase[2] = sid3;
      LastVolume[0] = LastVolume[1] = LastVolume[2] = 0;
      ArmPerCycleQ16 = (uint32_t)(((uint64_t)F_CPU_ACTUAL << 16) / clockHz);
      LeadArm = (uint32_t)(((uint64_t)LeadCycles * ArmPerCycleQ16) >> 16);
      ChainArm = (uint32_t)(((uint64_t)ChainCycles * ArmPerCycleQ16) >> 16);
      const uint32_t realHz = realNtsc ? 1022727 : 985248, perLine = realNtsc ? 65 : 63;
      LinesPerFrame = realNtsc ? 263 : 312;
      ArmPerLine = (uint32_t)((uint64_t)F_CPU_ACTUAL * perLine / realHz);
      HoldTiming.busPerArmQ32 = (uint32_t)(((uint64_t)realHz << 32) / F_CPU_ACTUAL);
      HoldTiming.halfArm = F_CPU_ACTUAL / realHz / 2;
      EdgeGapArm = (uint32_t)((uint64_t)F_CPU_ACTUAL * 3 / (2 * realHz));
      ArmPerFrame = ArmPerLine * LinesPerFrame;
      DispHoldArm = (uint32_t)((uint64_t)F_CPU_ACTUAL * DispHoldCycles / realHz);
      SoloRoomArm = DispHoldArm + 3 * LeadArm;
      IdleWakeArm = F_CPU_ACTUAL / 4;
      quietSetUp();
      wakeSnoop();
      QuietMinArm = (uint32_t)((uint64_t)F_CPU_ACTUAL * QuietMinCycles / realHz);
      QuietEarlyArm = (uint32_t)((uint64_t)F_CPU_ACTUAL * QuietEarlyCycles / realHz);
      QuietUnits = MissedWakes = 0;
      QuietSinceMs = millis();
      WakeArm = ARM_DWT_CYCCNT;
      Head = Count = 0;
      NextCall = 0;
      HaveNext = Holding = HoldOff = CallsOff = false;
      DispPending = RasterKnown = false;
      DispCount = DispIndex = DispOffset = 0;
      DispBytes = DispHolds = RasterReads = 0;
      FramesDone = Calls = Writes = BaWaits = LateCalls = Chained = LateWrites = 0;
      MinSlackArm = INT32_MAX;
      fBusSnoop = snoop;
      asm volatile("" ::: "memory");   // fBusSnoop is not volatile: keep the store
   }

   // Asks for no more holds and waits for a call that already has one to finish; false if it
   // does not within waitmS. Stays held off until begin.
   static FLASHMEM bool holdOff(uint32_t waitmS)
   {
      HoldOff = true;
      wakeSnoop();
      const uint32_t began = millis();
      while (Holding)
         if (millis() - began >= waitmS) return false;
      return true;
   }

   // Stops the calls and waits for a hold already under way to finish, as holdOff, but the
   // screen still goes out. Until resume or begin.
   static FLASHMEM bool pause(uint32_t waitmS)
   {
      CallsOff = true;
      const uint32_t began = millis();
      while (Holding)
         if (millis() - began >= waitmS) return false;
      return true;
   }

   // Takes the snoop out once no hold is under way, so none is left asserted. A screen update
   // still going is dropped: its spans were never all written, and show() starts the next.
   static FLASHMEM void end()
   {
      holdOff(100);
      HaveNext = false;
      DispPending = false;
      KeysWanted = false;
      EdgeWanted = false;
      Count = 0;
      fBusSnoop = nullptr;
      asm volatile("" ::: "memory");   // fBusSnoop is not volatile: keep both stores
   }

   // Hands the snoop `n` spans to write; false while the last show() still has bytes to go.
   // The spans and their bytes must stay as they are until DispPending is false.
   static FLASHMEM bool show(const SidSpan *spans, uint16_t n)
   {
      if (DispPending) return false;
      DispSpans = spans;
      DispCount = n;
      DispIndex = DispOffset = 0;
      asm volatile("" ::: "memory");   // the spans are in place before the snoop may read them
      DispPending = n > 0;
      WakeArm = ARM_DWT_CYCCNT;
      wakeSnoop();
      return true;
   }

   // Asks for a scan of the keyboard; KeyMatrix holds it once KeysWanted is false again.
   static FLASHMEM void scanKeys()
   {
      KeysWanted = true;
      WakeArm = ARM_DWT_CYCCNT;
      wakeSnoop();
   }

   // Asks for where a real line begins (EdgeWanted); EdgeNew once it is in.
   static FLASHMEM void findEdge()
   {
      EdgeNew = false;
      EdgeWanted = true;
      WakeArm = ARM_DWT_CYCCNT;
      wakeSnoop();
   }

   // The emulated cycle's length in ARM cycles, 16.16: the phase lock's measure of the real
   // machine's, or the tune's clock again, which begin set.
   static MASKEDRUN void setRate(uint32_t armPerCycleQ16)
   {
      const uint32_t lead = (uint32_t)(((uint64_t)LeadCycles * armPerCycleQ16) >> 16);
      const uint32_t chain = (uint32_t)(((uint64_t)ChainCycles * armPerCycleQ16) >> 16);
      __disable_irq();
      ArmPerCycleQ16 = armPerCycleQ16;
      LeadArm = lead;
      ChainArm = chain;
      if (HaveNext) aim();
      unmask(ARM_DWT_CYCCNT);   // a call can be due sooner at the new rate
      __enable_irq();
   }

   // Ends a pause with the queued calls moved later, so the next one is due leadArm from now
   // and the rest keep their spacing. Returns how far they moved (mod 2^32, as every time here
   // is), for the caller's own clock; 0 with an empty ring.
   static MASKEDRUN uint32_t resume(uint32_t leadArm)
   {
      __disable_irq();
      uint32_t moved = 0;
      if (HaveNext)
      {
         moved = ARM_DWT_CYCCNT + leadArm - NextDue;
         NextDue = NextDue + moved;
         for (uint8_t i = 0; i < Count; i++) Ring[(Head + i) & 1].base += moved;
      }
      CallsOff = false;
      WakeArm = ARM_DWT_CYCCNT;
      unmask(WakeArm);
      __enable_irq();
      return moved;
   }

   // False when the ring is full. `base`, the time the frame's cycle 0 is due, comes back moved
   // later if the player could not start the frame's first call in time: from an empty ring the
   // snoop may be in a hold of its own (SoloRoomArm), otherwise the call needs its lead and grant.
   static MASKEDRUN bool queue(const SidFrame *frame, uint32_t &base)
   {
      __disable_irq();
      const bool room = Count < 2;
      if (room)
      {
         const uint32_t first = frame->callCount ? (uint32_t)(((uint64_t)frame->calls[0].at * ArmPerCycleQ16) >> 16) : 0;
         const int32_t ahead = (int32_t)(base + first - ARM_DWT_CYCCNT);
         const int32_t need = (int32_t)(HaveNext ? 2 * LeadArm : SoloRoomArm);
         if (ahead < need) base += (uint32_t)(need - ahead);
         Ring[(Head + Count) & 1] = Slot{frame, base};
         Count = Count + 1;
         if (!HaveNext)
         {
            aim();
            WakeArm = ARM_DWT_CYCCNT;
            unmask(WakeArm);
         }
      }
      __enable_irq();
      return room;
   }

   // Whether a hold is in progress, or the next queued call is due within arm cycles of now and
   // the player is not held off or paused (a paused player's next call is overdue, and waits anyway).
   static MASKEDRUN bool busySoon(uint32_t arm)
   {
      __disable_irq();
      const bool soon = Holding || (!HoldOff && !CallsOff && HaveNext && (int32_t)(NextDue - ARM_DWT_CYCCNT) < (int32_t)arm);
      __enable_irq();
      return soon;
   }
}
