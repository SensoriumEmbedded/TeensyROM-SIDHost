// SPDX-License-Identifier: MIT
//
// The C64 a SID tune plays in, emulated: a cycle-stepped 6510 (m6502.h), two
// CIAs (m6526.h), the VIC-II's raster counter, raster interrupt, badlines and
// sprite fetches, the memory banking, and a SID that records every register write with its cycle. The
// recorded writes are what the host replays to the real SID chip by DMA, and
// the register image is what the visualizer reads.
//
// Phase 1 is the PSID environment from HVSC's SID_file_format.txt: a small
// driver in a free page of C64 RAM calls init and then play from the raster or
// CIA interrupt, and an 8 KB pseudo-KERNAL supplies only the vectors and the
// interrupt entry/exit the driver and the tunes expect. No ROM image ships: an
// RSID runs on the machine's own KERNAL and BASIC when the caller has them.
//
// Plain C++17, no Arduino dependencies; the native harness in tests/
// compiles the same files. The caller owns every memory block (on the Teensy they
// live in the RAM2 arena), so this class holds pointers only.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "SidFile.h"
#include "SidSynth.h"
#include "m6502.h"
#include "m6526.h"

struct SidWrite
{
   uint32_t cycle;   // machine cycle of the write, from the SidMachine's running counter
   uint16_t addr;    // the full address written ($D400-$D7FF, or a header-named second/third SID)
   uint8_t value;
};

struct SidRead { uint32_t cycle; uint16_t pc, addr; uint8_t value; };  // an I/O or processor-port read, for the harness

struct SidMachineMem
{
   uint8_t *ram;     // 64 KB
   uint8_t *kernal;  // 8 KB, $E000-$FFFF
   uint8_t *basic;   // 8 KB, $A000-$BFFF
   uint8_t *color;   // 1 KB, $D800-$DBFF
   // kernal and basic hold a real C64's ROMs (romsUsable says they will do). An RSID runs on
   // them, its reset vector patched; a PSID's start overwrites them with the pseudo-KERNAL.
   bool realRoms = false;
};

class SidMachine
{
public:
   static constexpr uint32_t PAL_CYCLES_PER_LINE = 63, PAL_LINES = 312;
   static constexpr uint32_t NTSC_CYCLES_PER_LINE = 65, NTSC_LINES = 263;
   static constexpr uint16_t PAL_TIMER = 0x4025, NTSC_TIMER = 0x4295;  // 60 Hz CIA periods the format description names
   static constexpr uint16_t DRIVER_MARKER = 0xDFFF;                    // the driver stores here when play returns; a tune's own write there is a SID 2/3 write

   void init(const SidMachineMem &mem, bool ntsc);
   // The entry points the boot calls are there: the KERNAL's jump table, and BASIC's cold start
   // with the two calls it makes first. Checked against the stock 901227-03 and 901226-01, and
   // JiffyDOS.
   static bool romsUsable(const uint8_t *kernal, const uint8_t *basic);
   bool load(const SidHeader &h);     // remembers the tune and picks the driver page; false if no page is free
   void start(uint8_t song0);         // cold start: clears RAM, loads the tune, runs the driver for song0 (0-based)
   // The same cold start as a real C64 gets it when the host hands it this RAM image
   // (SIDHost's capture mode): the CIAs and the VIC as a reset leaves them, and the
   // CPU entering through a prologue in the driver page that sets them up the way
   // start() does in C++. blank also turns the screen off, so neither VIC takes
   // badlines. Returns the prologue's address.
   uint16_t startNative(uint8_t song0, bool blank);
   static constexpr uint8_t NATIVE_START = 0x60;  // the prologue's offset in the driver page: after the driver's 82 bytes at most, 95 bytes long
   void tick();                       // one machine cycle
   void runFrame();                   // one video frame of cycles, the driver's idle loop fast-forwarded
   uint32_t cyclesPerFrame() const { return cyclesPerLine_ * linesPerFrame_; }
   uint16_t cyclesPerLine() const { return (uint16_t)cyclesPerLine_; }
   uint16_t linesPerFrame() const { return (uint16_t)linesPerFrame_; }
   // Where the beam is for the next cycle, in cycles into its frame: line 0's first cycle is VIC cycle 1.
   uint32_t rasterCycle() const { return line_ * cyclesPerLine_ + lineCycle_; }
   bool ntsc() const { return ntsc_; }
   uint16_t driverPage() const { return driverPage_; }
   // The last start ran on the caller's ROMs. False after a boot that did not reach its wait
   // within 8 frames: that start and every later one run on the pseudo-KERNAL, which was built
   // over the caller's ROMs.
   bool realRoms() const { return realRoms_; }

   // Register-write capture. The buffer is the caller's; when it fills, later
   // writes are dropped and writeOverflow() says so.
   void setWriteBuffer(SidWrite *buffer, uint32_t capacity) { writes_ = buffer; writeCap_ = capacity; writeCount_ = 0; writeOverflow_ = false; }
   void clearWrites() { writeCount_ = 0; writeOverflow_ = false; }
   uint32_t writeCount() const { return writeCount_; }
   bool writeOverflow() const { return writeOverflow_; }
   const uint8_t *sidRegs() const { return sid_; }   // SID #1: the last value written to each of $D400-$D41F
   // Optional log of reads from $D000-$DFFF and $00/$01, the places where an
   // emulation can answer differently from another; the harness prints it.
   void setReadLog(SidRead *buffer, uint32_t capacity) { reads_ = buffer; readCap_ = capacity; readCount_ = 0; }
   uint32_t readCount() const { return readCount_; }
   void clearReads() { readCount_ = 0; }
   uint32_t cycle() const { return cycle_; }
   uint32_t playCalls() const { return playCalls_; } // driver-counted returns from play; stays 0 when the tune owns its IRQ
   bool driverCallsPlay() const { return playAddr_ != 0; }
   uint16_t rasterLine() const { return line_; }
   uint8_t cpuPort() const { return cpuPort_; }

   // A look inside, for the harness to say where a tune that stopped is sitting.
   struct Probe { uint16_t pc, sp, irqVector; uint8_t p, port, vicMask, vicIrq, cia1Imr, cia1Icr, cia1Cra; uint16_t cia1Latch; };
   Probe probe() const
   {
      return Probe{cpu_.PC, (uint16_t)(0x100 | cpu_.S), (uint16_t)(mem_.ram[0x314] | (mem_.ram[0x315] << 8)), cpu_.P, cpuPort_,
                   vic_[0x1A], vicIrq_, cia1_.intr.imr, cia1_.intr.icr, cia1_.ta.cr, cia1_.ta.latch};
   }
   uint8_t ram(uint16_t a) const { return mem_.ram[a]; }

   // Reads of OSC3 and ENV3 answer 3 and 0, as siddump does, instead of the model's
   // values: for comparing with it. flatIo answers what was written to them instead.
   bool fixedReads = false;
   SidSynth::Chip sidChip = SidSynth::Mos6581;   // the real chip the OSC3 reads answer as
   // Reads of VIC, CIA and SID registers answer the last value written to them
   // instead of the live chip, which is what a timing-free player such as siddump does.
   // For telling an emulation difference from a reference's limitation; never on
   // the Teensy.
   bool flatIo = false;
   uint32_t mirrorWrites() const { return mirrorWrites_; }  // SID #1 writes made through $D420-$D7FF
   uint32_t portReads() const { return portReads_; }        // the tune's own reads of $00/$01 (not the driver's)
   bool zeroRegsAtPlay = false;  // experiment: enter play with A=X=Y=0, as siddump does
   // runFrame skips the cycles the 6502 spends in the driver's idle loop, or in a loop of the
   // tune's that repeats unchanged, up to the next event that can end it. Off, every cycle is
   // ticked: the reference the harness compares with.
   bool fastIdle = true;
   // A CIA that only counts is not ticked until the CPU addresses it or its next event nears (see
   // tickCia). Off, both tick every cycle: the reference the harness compares with. Set it before
   // start(): a CIA already left untouched stays so until its next tick.
   bool lazyCia = true;
   // The VIC's badlines hold the 6510 as on a C64 (see tick). Off, the CPU never waits for the
   // VIC, as siddump's does not. Set it before start().
   bool badlines = true;
   // The VIC's sprite fetches hold the 6510 as badlines do (see spriteEvent). Off, sprites take no
   // cycles from the CPU. Set it before start().
   bool spriteDma = true;
   // A song starts with each chip's volume at 15, as libsidplayfp's reset leaves it: HVSC checks its
   // rips there, and some never set the volume. Off, the chips start at 0, as a reset and siddump
   // leave them. Set it before start().
   bool volumePreset = true;
   uint32_t idleCyclesSkipped() const { return skipped_; }  // since start(): what fastIdle saved
   // Since start(), both CIAs: what lazyCia saved, the cycles not yet caught up included.
   uint32_t ciaCyclesUntouched() const { return untouched_ + (cycle_ - lazy_[0].at) + (cycle_ - lazy_[1].at); }
   // The driver's marker stores go into the write buffer too, as writes to DRIVER_MARKER,
   // so a trace splits into play calls the way a capture of a real C64 does.
   bool recordMarker = false;

   // The VIC's sprite DMA (see spriteEvent), public for its test: MC and MCBASE per sprite, and a bit
   // per sprite for DMA on, the Y-expansion flip-flop, a $D017 bit cleared in cycle 15 (rule 7a), and
   // fetching on the line of the last check.
   struct Sprites
   {
      uint8_t mc[8], mcbase[8];
      uint8_t dma, ff, crunch, fetch;
   };
   static void spriteMcbase(Sprites &s);
   static void spriteCheck(Sprites &s, const uint8_t *vic, uint8_t rasterLow);
   static void spriteFetch(Sprites &s, uint8_t d017);
   // The BA-low cycles of the sprites in fetch: bit r is the r-th cycle from the check's.
   static uint32_t spriteWindows(uint8_t fetch);

private:
   static uint8_t portIn(void *user);
   static void portOut(uint8_t data, void *user);
   uint8_t read(uint16_t a);
   void write(uint16_t a, uint8_t v);
   uint8_t ioRead(uint16_t a);
   void ioWrite(uint16_t a, uint8_t v);
   void ciaWrite(m6526_t &cia, uint8_t reg, uint8_t value);
   void buildRoms();
   void installDriver(uint8_t song0);
   void begin(uint8_t song0);
   bool boot(uint8_t song0);
   void enter(uint16_t at);
   void presetVolumes();
   bool ciaSpeed(uint8_t song0) const;
   static uint8_t bankFor(uint16_t addr);
   void record(uint16_t a, uint8_t v);
   uint32_t idleSpan(uint32_t limit);
   uint32_t loopSpan(uint16_t pc, uint16_t from, uint32_t limit);
   uint32_t delaySpan(uint16_t pc, uint8_t count, uint32_t limit);
   bool countedBranch(uint16_t pc) const;
   bool codeByte(uint16_t a, uint8_t &op) const;
   bool idleIntact() const;
   bool countedLoop(uint16_t top, uint16_t branch, uint8_t &count, uint8_t &branchOp) const;
   uint32_t countOn(uint8_t count, uint8_t branchOp, uint32_t most);
   uint32_t eventSpan(uint32_t limit);
   bool linesQuiet() const;
   void loopVisit(bool quiet);
   void loopReadUntil(uint32_t until) { if ((int32_t)(until - loop_.ioUntil) < 0) loop_.ioUntil = until; }
   void skipCycles(uint32_t cycles);
   void vicEvent();
   void vicLineStart();
   void vicBadline();
   void vicSprites(uint8_t reg, uint8_t old);
   void spriteEvent();
   void spriteTail();
   bool spriteMatchLine() const;
   uint16_t nextVicEvent() const;
   bool spritesArmed() const { return spriteDma && (vic_[0x15] | sprites_.dma | sprites_.fetch) != 0; }
   uint32_t spriteMatchIn() const;
   uint32_t spriteFree(uint32_t limit) const;
   bool baWindow(uint32_t after, int32_t &start, uint32_t &end) const;
   uint32_t baFree(uint32_t limit) const;
   uint32_t stallSpan(uint32_t limit);
   struct CiaLazy
   {
      uint32_t at = 0;      // the CIA's state stands at this cycle: the ones before it are applied
      uint32_t until = 0;   // it may be left untouched in the cycles before this one
      bool irq = false;     // its interrupt line, as its last tick left it
   };
   void tickCia(m6526_t &c, CiaLazy &z, uint64_t cs, uint8_t pa);
   void catchUp();
   void todCatchUp();
   bool todAlarmArmed() const { return ((cia1_.intr.imr1 | cia2_.intr.imr1) & (1 << 2)) != 0; }

   SidMachineMem mem_{};
   bool ntsc_ = false;
   uint32_t cyclesPerLine_ = PAL_CYCLES_PER_LINE, linesPerFrame_ = PAL_LINES;
   SidHeader tune_{};
   bool loaded_ = false;
   bool realRoms_ = false;       // this start runs on the caller's ROMs: an RSID with mem.realRoms
   bool bootFailed_ = false;     // a boot on them timed out, and the pseudo-KERNAL is built over them
   uint16_t bootLoop_ = 0;       // the JMP the boot waits in, which enter() points at the driver
   uint16_t driverPage_ = 0, playAddr_ = 0, sid2_ = 0, sid3_ = 0;
   uint16_t inPlayAddr_ = 0, afterPlayAddr_ = 0;  // the driver's flag byte and post-play continuation, which the pseudo-KERNAL exit uses
   uint16_t idleAddr_ = 0;                        // the driver's JMP idle, which runFrame fast-forwards

   m6502_t cpu_{};
   m6526_t cia1_{}, cia2_{};
   CiaLazy lazy_[2]{};
   uint32_t todNext_ = 0, todFrac_ = 0;   // the next mains pulse on both CIAs' TOD pins: its cycle, and the fraction past it (1/65536)
   uint64_t pins_ = 0;
   uint8_t cpuPort_ = 0x37;
   uint8_t ciaSel_ = 0;          // 1 or 2 while the current cycle addresses that CIA

   uint8_t vic_[0x40]{};         // VIC register image; $D011 bit 7 and $D012 hold the raster compare
   uint16_t line_ = 0, lineCycle_ = 0, rasterCmp_ = 0;
   uint8_t vicIrq_ = 0;          // $D019 latch bits
   bool presetDue_ = false;      // the first runFrame writes volumePreset's volumes
   bool denLatch_ = false;       // the screen was on in some cycle of line $30: this frame has badlines
   bool baLine_ = false;         // this line has BA-low cycles: a badline's, or sprite fetches'
   uint32_t ba_[3]{};            // this line's BA-low cycles: bit n is lineCycle_ n
   uint16_t vicNext_ = PAL_CYCLES_PER_LINE;   // tick() calls vicEvent() when lineCycle_ reaches it
   Sprites sprites_{};

   uint8_t sid_[0x20]{};
   SidSynth synth_{};            // SID 1's oscillators and envelopes, for OSC3 and ENV3
   uint8_t ciaImage_[2][16]{};  // last values written to each CIA, for flatIo
   uint8_t portImage_[2] = {0, 0x37};  // $00/$01 as flat memory would hold them, for flatIo
   uint32_t mirrorWrites_ = 0, portReads_ = 0;
   SidRead *reads_ = nullptr;
   uint32_t readCap_ = 0, readCount_ = 0;
   SidWrite *writes_ = nullptr;
   uint32_t writeCap_ = 0, writeCount_ = 0;
   bool writeOverflow_ = false;
   uint32_t cycle_ = 0, playCalls_ = 0, skipped_ = 0, untouched_ = 0;
   uint32_t held_ = 0;   // cycles a badline held the CPU in, counted by runFrame with fastIdle

   // The loop the CPU may be in, as runFrame follows it: its top, and the state at the last
   // fetch there. dirty and ioUntil describe the iteration since.
   struct LoopTrack
   {
      uint32_t at = 0, period = 0;   // cycle of the last visit; the iteration before it, held cycles left out
      uint32_t held = 0;             // held_ at the last visit
      uint32_t ioUntil = 0;          // an I/O value the iteration read holds until this cycle
      uint16_t pc = 0xFFFF;
      uint8_t a = 0, x = 0, y = 0, s = 0, p = 0;
      bool quiet = false;            // no interrupt about to be taken at the last visit
      bool dirty = true;             // the iteration changed memory or chip state
      // countedLoop's answer for the branch at scanFrom, kept while the loop's iterations stay
      // clean: the count op and the branch, or count 0 for a loop that is not a counted one.
      bool scanned = false;
      uint16_t scanFrom = 0;
      uint8_t count = 0, branch = 0;
   };
   LoopTrack loop_{};
   uint16_t lastFetch_ = 0;
   uint32_t lastIdle_ = 0;   // cycle of the last fetch of the driver's JMP idle
   bool looping_ = false;    // loop_ is followed: the CPU has stayed away from the idle a while
};
