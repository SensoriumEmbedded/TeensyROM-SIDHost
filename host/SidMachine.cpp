// SPDX-License-Identifier: MIT
// See SidMachine.h. This file holds the chips implementations too (CHIPS_IMPL),
// so it is compiled exactly once per image.
#include <string.h>
#include <initializer_list>
// m6502.h asserts on unreachable decoder states; compiled out, so the firmware image
// does not carry newlib's assert path for a branch the generated decoder cannot take.
#ifndef NDEBUG
#define NDEBUG
#endif
#include <assert.h>
#define CHIPS_IMPL
#define CHIPS_ASSERT(c) ((void)0)
#include "SidMachine.h"
// On the Teensy, code lands in ITCM unless marked; the setup for a tune and a song runs from
// flash.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif
// The emulator's inner loop starts on a cache-line boundary. Where it lands otherwise depends on
// every function linked before it, and on the bench an unrelated change that moved it 44 bytes
// made the same code measurably slower.
#define SID_HOT __attribute__((aligned(32)))

// ------------------------------------------------------------------ setup

// BASIC's cold start, where $A000 points. It begins with two calls, BASIC's vectors and its RAM:
// $E453 and $E3BF on the stock ROM. JiffyDOS calls a routine of its own in place of $E453, so
// boot() takes both calls from the ROM.
static constexpr uint16_t BasicColdStart = 0xE394;

FLASHMEM bool SidMachine::romsUsable(const uint8_t *kernal, const uint8_t *basic)
{
   for (uint16_t at : {0xFF81, 0xFF84, 0xFF8A}) if (kernal[at - 0xE000] != 0x4C) return false;
   const uint8_t *cold = kernal + (BasicColdStart - 0xE000);
   return basic[0] == (uint8_t)BasicColdStart && basic[1] == (uint8_t)(BasicColdStart >> 8) && cold[0] == 0x20 && cold[3] == 0x20;
}

FLASHMEM void SidMachine::init(const SidMachineMem &mem, bool ntsc)
{
   mem_ = mem;
   ntsc_ = ntsc;
   cyclesPerLine_ = ntsc ? NTSC_CYCLES_PER_LINE : PAL_CYCLES_PER_LINE;
   linesPerFrame_ = ntsc ? NTSC_LINES : PAL_LINES;
   loaded_ = false;
}

// The bank the format description prescribes for calling an address: BASIC and
// KERNAL in below $A000, KERNAL only below $D000, I/O only from $E000, RAM only
// for a routine under the I/O area.
uint8_t SidMachine::bankFor(uint16_t addr)
{
   if (addr < 0xA000) return 0x37;
   if (addr < 0xD000) return 0x36;
   if (addr >= 0xE000) return 0x35;
   return 0x34;
}

FLASHMEM bool SidMachine::load(const SidHeader &h)
{
   tune_ = h;
   loaded_ = false;
   playAddr_ = h.playAddr;
   sid2_ = sidExtraAddr(h.sid2Addr);
   sid3_ = sidExtraAddr(h.sid3Addr);

   // The driver takes one page the tune does not, visible in every bank it can
   // run in ($0400-$9FFF and $C000-$CFFF): the header's relocation range when it
   // names one, else the lowest free page from $0400, the PlaySID convention.
   // The pages next to a tune's load range are the wrong choice: players keep
   // workspace there without declaring it, and a trial that put the driver after
   // or before the tune stopped 28 of 5,000 tunes that play from $0400.
   auto usable = [&](uint16_t page) {
      const uint16_t lo = (uint16_t)(page << 8), hi = (uint16_t)(lo | 0xFF);
      const bool bankable = (page >= 0x04 && page <= 0x9F) || (page >= 0xC0 && page <= 0xCF);
      return bankable && (hi < h.loadAddr || lo > h.loadEnd);
   };
   driverPage_ = 0;
   if (h.startPage != 0 && h.startPage != 0xFF && h.pageLength != 0 && usable(h.startPage)) driverPage_ = h.startPage;
   for (uint16_t page = 0x04; !driverPage_ && page <= 0xCF; page++) if (usable(page)) driverPage_ = page;
   if (!driverPage_) return false;
   loaded_ = true;
   return true;
}

// The pseudo-KERNAL: RTS everywhere a tune might stray into, plus the vectors
// and the interrupt entry and exit sequences at the addresses tunes jump to.
// A play routine ripped from a program's own IRQ handler often leaves through
// JMP $EA31, $EA7E or $EA81 instead of RTS; while the driver is inside play, that
// exit drops the JSR return address and continues in the driver, so its own frame
// unwinds. Outside play (a tune running its own IRQ) it is the plain KERNAL exit.
// Every entry into the KERNAL's IRQ body, $EA31 and the $EA34 and $EA7B that tunes
// also jump to, reaches $EA7E's read of $DC0D, as the real one does: a handler that
// relies on it to acknowledge CIA 1 would otherwise be interrupted again at once.
FLASHMEM void SidMachine::buildRoms()
{
   memset(mem_.kernal, 0x60, 0x2000);
   memset(mem_.basic, 0x60, 0x2000);
   uint8_t *k = mem_.kernal;
   auto put = [&](uint16_t addr, std::initializer_list<uint8_t> bytes) {
      uint8_t *p = k + (addr - 0xE000);
      for (uint8_t b : bytes) *p++ = b;
   };
   put(0xEA31, {0x4C, 0x7E, 0xEA});                                     // JMP $EA7E: the IRQ body is skipped
   put(0xEA34, {0x4C, 0x7E, 0xEA});
   put(0xEA7B, {0x4C, 0x7E, 0xEA});
   put(0xEA7E, {0xAD, 0x0D, 0xDC});                                     // LDA $DC0D, falls into $EA81, as in the KERNAL
   put(0xFEBC, {0x4C, 0x81, 0xEA});                                     // the NMI exit: same pulls, same handling
   put(0xEA81, {0xAD, (uint8_t)inPlayAddr_, (uint8_t)(inPlayAddr_ >> 8), // LDA inPlay
                0xD0, 0x06,                                              // BNE +6
                0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40,                      // PLA TAY PLA TAX PLA RTI
                0x68, 0x68, 0x4C, (uint8_t)afterPlayAddr_, (uint8_t)(afterPlayAddr_ >> 8)}); // PLA PLA JMP afterPlay
   put(0xFE43, {0x78, 0x6C, 0x18, 0x03});                               // NMI: SEI JMP ($0318)
   put(0xFE47, {0x40});                                                 // default NMI handler: RTI
   put(0xFE66, {0x4C, 0x81, 0xEA});                                     // default BRK handler: back out through $EA81
   put(0xFF48, {0x48, 0x8A, 0x48, 0x98, 0x48, 0xBA, 0xBD, 0x04, 0x01,   // PHA TXA PHA TYA PHA TSX LDA $0104,X
                0x29, 0x10, 0xF0, 0x03, 0x6C, 0x16, 0x03, 0x6C, 0x14, 0x03}); // AND #$10 BEQ +3 JMP ($0316) JMP ($0314)
   const uint16_t entry = (uint16_t)(driverPage_ << 8);
   put(0xFFFA, {0x43, 0xFE, (uint8_t)entry, (uint8_t)(entry >> 8), 0x48, 0xFF});
}

// The driver, assembled by hand into its page:
//
//   entry:   SEI CLD LDX #$FF TXS LDA #$2F STA $00 LDA #bank(init) STA $01
//            LDA #song LDX #0 LDY #0 [CLI: an RSID] JSR init CLI
//   idle:    JMP idle
//   nmi:     RTI
//   irqRaw:  PHA TXA PHA TYA PHA              ; entered from $FFFE with the KERNAL banked out
//   irqBody: LDA $01 PHA LDA #bank(play) STA $01
//            LDA $DC0D LDA #$01 STA $D019      ; acknowledge both interrupt sources
//            STA inPlay LDA #$00 JSR play
//   after:   LDA #$00 STA inPlay LDA #bank(play) STA $01 STA $DFFF  ; the marker store counts the call
//            PLA STA $01 PLA TAY PLA TAX PLA RTI
//   inPlay:  one byte, the page's last
//
// $01 is left where init put it: a tune that banks the KERNAL out to use $FFFE
// expects that to stick, and the RAM copies of the vectors cover that case.
//
// On the real ROMs the machine has booted before the driver is written (boot()), so an RSID's
// driver only calls init the way a SYS from BASIC would, $01 = $37, and the vectors are the
// KERNAL's:
//
//   entry:   SEI CLD LDX #$FF TXS LDA #$2F STA $00 LDA #$37 STA $01
//            LDA #song LDX #0 LDY #0 CLI JSR init CLI
//   idle:    JMP idle
//   nmi:     RTI
//
// Init runs with interrupts on, as after a SYS and as libsidplayfp calls an RSID's: some set their
// vector in init and wait there for the first interrupt. A PSID's init keeps them off, as there.
//
// A BASIC tune is LOADed and RUN. The load leaves the program's end in VARTAB and its lines
// linked (written here); RUN turns the KERNAL's messages off, clears the variables and BASIC's
// stack, and starts the interpreter at the first line. The tune reads its song from $030C, where
// a SYS takes A from. It never comes back: a program that ends waits in BASIC's READY loop.
//
//   entry:   SEI CLD LDX #$FF TXS LDA #$2F STA $00 LDA #$37 STA $01
//            LDA #$00 JSR SETMSG JSR CLR CLI JMP NEWSTT
//   idle:    JMP idle
//   nmi:     RTI
//
// Without the machine's own ROMs there is no BASIC to run it, and the driver idles instead.
static constexpr uint16_t BasicTxtTab = 0x2B, BasicVarTab = 0x2D, BasicSong = 0x030C;
static constexpr uint16_t BasicClr = 0xA659, BasicNewStt = 0xA7AE, KernalSetMsg = 0xFF90;

// The links LOAD writes (BASIC's LNKPRG, $A533): each line's link points past the zero that ends it,
// found from the line's fifth byte on. A link whose high byte is 0 ends the program.
static FLASHMEM void relinkBasic(uint8_t *ram, uint16_t line)
{
   while (ram[(uint16_t)(line + 1)])
   {
      uint8_t y = 4;
      unsigned scanned = 0;
      do { y++; } while (ram[(uint16_t)(line + y)] && ++scanned < 256);
      const uint16_t next = (uint16_t)(line + y + 1);
      if (scanned >= 256 || next < line) return;   // the ROM would loop forever, or the next line wraps past $FFFF
      ram[line] = (uint8_t)next;
      ram[(uint16_t)(line + 1)] = (uint8_t)(next >> 8);
      line = next;
   }
}

FLASHMEM void SidMachine::installDriver(uint8_t song0)
{
   const uint16_t base = (uint16_t)(driverPage_ << 8);
   inPlayAddr_ = (uint16_t)(base + 0xFF);
   uint8_t *d = mem_.ram + base;
   uint8_t n = 0;
   auto emit = [&](std::initializer_list<uint8_t> bytes) { for (uint8_t b : bytes) d[n++] = b; };
   auto lo = [](uint16_t a) { return (uint8_t)a; };
   auto hi = [](uint16_t a) { return (uint8_t)(a >> 8); };
   auto vec = [&](uint16_t at, uint16_t to) { mem_.ram[at] = (uint8_t)to; mem_.ram[at + 1] = (uint8_t)(to >> 8); };
   if (realRoms_)
   {
      emit({0x78, 0xD8, 0xA2, 0xFF, 0x9A, 0xA9, 0x2F, 0x85, 0x00, 0xA9, 0x37, 0x85, 0x01});
      if (tune_.basic)
      {
         vec(BasicTxtTab, tune_.loadAddr);
         vec(BasicVarTab, (uint16_t)(tune_.loadEnd + 1));
         relinkBasic(mem_.ram, tune_.loadAddr);
         mem_.ram[BasicSong] = song0;
         emit({0xA9, 0x00, 0x20, lo(KernalSetMsg), hi(KernalSetMsg), 0x20, lo(BasicClr), hi(BasicClr), 0x58,
               0x4C, lo(BasicNewStt), hi(BasicNewStt)});
      }
      else emit({0xA9, song0, 0xA2, 0x00, 0xA0, 0x00, 0x58, 0x20, lo(tune_.initAddr), hi(tune_.initAddr), 0x58});
      idleAddr_ = (uint16_t)(base + n);   // a BASIC tune never reaches it
      emit({0x4C, lo(idleAddr_), hi(idleAddr_)});
      const uint16_t nmi = (uint16_t)(base + n);
      emit({0x40});
      afterPlayAddr_ = 0;
      // RAM copies of the hardware vectors, for a tune that banks the KERNAL out before it sets
      // its own.
      vec(0xFFFA, nmi);
      vec(0xFFFC, base);
      vec(0xFFFE, nmi);
      return;
   }
   emit({0x78, 0xD8, 0xA2, 0xFF, 0x9A, 0xA9, 0x2F, 0x85, 0x00, 0xA9, bankFor(tune_.initAddr), 0x85, 0x01});
   emit({0xA9, song0, 0xA2, 0x00, 0xA0, 0x00});
   if (tune_.rsid && !tune_.basic) emit({0x58});   // as on the real ROMs
   if (!tune_.basic) emit({0x20, lo(tune_.initAddr), hi(tune_.initAddr)});
   emit({0x58});
   const uint8_t idle = n;
   idleAddr_ = (uint16_t)(base + idle);
   emit({0x4C, lo(base + idle), hi(base + idle)});
   const uint8_t nmi = n;
   emit({0x40});
   const uint8_t irqRaw = n;
   emit({0x48, 0x8A, 0x48, 0x98, 0x48});
   const uint8_t irqBody = n;
   emit({0xA5, 0x01, 0x48, 0xA9, bankFor(playAddr_), 0x85, 0x01, 0xAD, 0x0D, 0xDC, 0xA9, 0x01, 0x8D, 0x19, 0xD0});
   // A is still 1 from the $D019 store, so it marks inPlay; play gets A = 0, as libsidplayfp's
   // driver and siddump call it, in the bytes and cycles of the old LDA #$01 STA inPlay.
   emit({0x8D, lo(inPlayAddr_), hi(inPlayAddr_), 0xA9, 0x00});
   if (zeroRegsAtPlay) emit({0xA2, 0x00, 0xA0, 0x00});
   emit({0x20, lo(playAddr_), hi(playAddr_)});
   afterPlayAddr_ = (uint16_t)(base + n);
   // Play may return with I/O banked out (players that keep data under $D000 do), so
   // the marker store puts the play bank back first; the caller's $01 is restored after.
   emit({0xA9, 0x00, 0x8D, lo(inPlayAddr_), hi(inPlayAddr_), 0xA9, bankFor(playAddr_), 0x85, 0x01, 0x8D, lo(DRIVER_MARKER), hi(DRIVER_MARKER)});
   emit({0x68, 0x85, 0x01, 0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40});

   // KERNAL-in vectors in page 3, and RAM copies of the hardware vectors for a tune
   // that banks the KERNAL out. A tune with play = 0 installs its own IRQ handler,
   // so those stay at the KERNAL defaults.
   vec(0x0314, playAddr_ ? (uint16_t)(base + irqBody) : 0xEA31);
   vec(0x0316, 0xFE66);
   vec(0x0318, 0xFE47);
   vec(0xFFFA, (uint16_t)(base + nmi));
   vec(0xFFFC, base);
   vec(0xFFFE, playAddr_ ? (uint16_t)(base + irqRaw) : (uint16_t)(base + nmi));
   mem_.ram[0x02A6] = ntsc_ ? 0 : 1;
}

void SidMachine::ciaWrite(m6526_t &cia, uint8_t reg, uint8_t value)
{
   catchUp();
   uint64_t p = M6526_CS | (reg & M6526_RS);
   M6526_SET_DATA(p, value);
   M6526_SET_PAB(p, 0xFF, 0xFF);
   m6526_tick(&cia, p);
   for (CiaLazy &z : lazy_) z.until = z.at;
}

bool SidMachine::ciaSpeed(uint8_t song0) const { return sidSpeedIsCia(tune_, song0) || tune_.rsid; }

// RAM, ROMs, chips at their reset state, and the CPU about to fetch the reset vector.
// The CIAs' TOD pins take the mains frequency: 50 Hz with a PAL machine, 60 Hz with an NTSC one, as
// VICE pairs them. A pulse is applied when something could see it: at the next tick of either CIA
// (tickCia, todCatchUp), which comes on time while a CIA's alarm interrupt is on (eventSpan).
static uint32_t todPeriodQ16(bool ntsc)
{
   return ntsc ? (uint32_t)(14318182ULL * 65536 / (14 * 60)) : (uint32_t)(17734475ULL * 65536 / (18 * 50));
}

FLASHMEM void SidMachine::begin(uint8_t song0)
{
   memset(mem_.ram, 0, 0x10000);
   memset(mem_.color, 0, 0x400);
   realRoms_ = mem_.realRoms && tune_.rsid && !bootFailed_;
   if (!realRoms_)
   {
      memcpy(mem_.ram + tune_.loadAddr, tune_.data, tune_.dataLen);
      installDriver(song0);
      buildRoms();
   }

   memset(vic_, 0, sizeof vic_);
   memset(sid_, 0, sizeof sid_);
   memset(ciaImage_, 0, sizeof ciaImage_);
   portImage_[0] = 0; portImage_[1] = 0x37;
   mirrorWrites_ = 0;
   portReads_ = 0;
   line_ = lineCycle_ = 0;
   rasterCmp_ = 0;
   vicIrq_ = 0;
   denLatch_ = baLine_ = false;
   ba_[0] = ba_[1] = ba_[2] = 0;
   sprites_ = Sprites{};
   sprites_.ff = 0xFF;   // rule 1: a flip-flop stays set while its $D017 bit is clear
   vicNext_ = (uint16_t)cyclesPerLine_;
   cycle_ = 0;
   synth_.reset(0, 1 << 2);   // OSC3 and ENV3 show voice 3 alone
   synth_.chip = sidChip;
   playCalls_ = 0;
   skipped_ = untouched_ = held_ = 0;
   loop_ = LoopTrack{};
   lastFetch_ = 0;
   lastIdle_ = cycle_;
   looping_ = false;
   clearWrites();
   m6526_init(&cia1_);
   m6526_init(&cia2_);
   for (CiaLazy &z : lazy_) z = CiaLazy{};
   todNext_ = todPeriodQ16(ntsc_) >> 16;
   todFrac_ = todPeriodQ16(ntsc_) & 0xFFFF;

   m6502_desc_t desc{};
   desc.m6510_in_cb = portIn;
   desc.m6510_out_cb = portOut;
   desc.m6510_user_data = this;
   desc.m6510_io_pullup = 0x17;
   desc.m6510_io_floating = 0xC8;
   pins_ = m6502_init(&cpu_, &desc);
   cpuPort_ = 0x37;
   if (realRoms_ && !boot(song0))
   {
      bootFailed_ = true;
      begin(song0);
      return;
   }
   // The writes go out with the first frame: each frame records into a buffer set just before it
   // (SidFramePair::produce), so one recorded here would be lost.
   if (volumePreset)
   {
      sid_[0x18] = 0x0F;
      synth_.write(0x18, 0x0F, cycle_);
   }
   presetDue_ = volumePreset;
}

// A real C64 boots before a tune is loaded into it, so the KERNAL's screen clear cannot reach a
// driver or tune in $0400-$07FF. boot() does the same: from the reset, a bootstrap in the stack
// page makes the calls the stub's start-up made on the real machine (IOINIT, RESTOR, CINT) and
// the first two of BASIC's cold start, and waits in a JMP to itself while the tune and the driver
// are written. enter() points that JMP at the driver. It waits with interrupts on, as BASIC's READY
// loop does before a SYS: the KERNAL's interrupt acknowledges CIA 1's timer every jiffy, so no
// interrupt is pending when init runs, and a tune that enables interrupts before it has set its
// own vector is not interrupted at once. RAMTAS is not called: it takes about a million cycles,
// and on the real machine it ran with the stub's cartridge in, so it found the top of memory at
// $8000. RAM starts cleared, and its pointers are set here as it sets them on a C64 with
// nothing plugged in. The boot's cycles are not counted. False if the wait was not reached.
FLASHMEM bool SidMachine::boot(uint8_t song0)
{
   static const uint8_t code[] = {0x78, 0xD8, 0xA2, 0xFF, 0x9A,                     // SEI CLD LDX #$FF TXS
                                  0x20, 0x84, 0xFF, 0x20, 0x8A, 0xFF, 0x20, 0x81, 0xFF, // IOINIT RESTOR CINT
                                  0, 0, 0, 0, 0, 0,                                 // BASIC's vectors and RAM, from the ROM
                                  0x58, 0x4C, 0x00, 0x00};                          // CLI JMP *
   static constexpr uint16_t Bootstrap = 0x0100, Calls = Bootstrap + 14, Loop = Bootstrap + sizeof code - 3;
   memcpy(mem_.ram + Bootstrap, code, sizeof code);
   memcpy(mem_.ram + Calls, mem_.kernal + (BasicColdStart - 0xE000), 6);
   mem_.ram[Loop + 1] = (uint8_t)Loop;
   mem_.ram[Loop + 2] = (uint8_t)(Loop >> 8);
   mem_.ram[0x0282] = 0x08;   // RAMTAS's bottom and top of memory, screen page and tape buffer
   mem_.ram[0x0284] = 0xA0;
   mem_.ram[0x0288] = 0x04;
   mem_.ram[0xB2] = 0x3C;
   mem_.ram[0xB3] = 0x03;
   mem_.kernal[0x1FFC] = (uint8_t)Bootstrap;
   mem_.kernal[0x1FFD] = (uint8_t)(Bootstrap >> 8);
   // CINT waits up to a frame for raster line 0; its screen clear is about 37,000 cycles.
   bool waiting = false;
   for (uint32_t n = 8 * cyclesPerFrame(); n && !waiting; n--)
   {
      tick();
      waiting = (pins_ & M6502_SYNC) && M6502_GET_ADDR(pins_) == Loop;
   }
   if (!waiting) return false;
   bootLoop_ = Loop;
   memcpy(mem_.ram + tune_.loadAddr, tune_.data, tune_.dataLen);
   installDriver(song0);
   catchUp();
   todCatchUp();
   todNext_ -= cycle_;
   cycle_ = 0;
   for (CiaLazy &z : lazy_) z.at = z.until = 0;
   mirrorWrites_ = portReads_ = 0;
   loop_ = LoopTrack{};
   lastFetch_ = 0;
   lastIdle_ = 0;
   clearWrites();
   clearReads();
   return true;
}

FLASHMEM void SidMachine::presetVolumes()
{
   presetDue_ = false;
   record(0xD418, 0x0F);
   if (sid2_) record((uint16_t)(sid2_ + 0x18), 0x0F);
   if (sid3_) record((uint16_t)(sid3_ + 0x18), 0x0F);
}

FLASHMEM void SidMachine::enter(uint16_t at)
{
   mem_.ram[bootLoop_ + 1] = (uint8_t)at;
   mem_.ram[bootLoop_ + 2] = (uint8_t)(at >> 8);
}

FLASHMEM void SidMachine::start(uint8_t song0)
{
   if (!loaded_) return;
   begin(song0);
   // The KERNAL has set the RSID environment up already: CIA 1's timer by IOINIT and CINT, the
   // raster compare by CINT's VIC table.
   if (realRoms_) { enter((uint16_t)(driverPage_ << 8)); return; }

   // The format description's default environment: CIA 1 timer A at 60 Hz and
   // running, its interrupt on for a CIA-speed song and for every RSID; the
   // raster interrupt on only for a VBI PSID, set to line $137 but off for an
   // RSID; everything else off. startNative's prologue must set the same.
   const bool cia = ciaSpeed(song0);
   const uint16_t period = ntsc_ ? NTSC_TIMER : PAL_TIMER;
   ciaWrite(cia1_, M6526_REG_ICR, 0x7F);
   ciaWrite(cia2_, M6526_REG_ICR, 0x7F);
   ciaWrite(cia1_, M6526_REG_TALO, (uint8_t)period);
   ciaWrite(cia1_, M6526_REG_TAHI, (uint8_t)(period >> 8));
   ciaWrite(cia1_, M6526_REG_CRA, 0x11);
   if (cia) ciaWrite(cia1_, M6526_REG_ICR, 0x81);
   vic_[0x11] = tune_.rsid ? 0x9B : 0x1B;
   vic_[0x12] = tune_.rsid ? 0x37 : 0x00;
   rasterCmp_ = tune_.rsid ? 0x137 : 0;
   vic_[0x1A] = cia ? 0x00 : 0x01;
}

// The prologue, assembled by hand at NATIVE_START in the driver page:
//
//   SEI LDA #v STA $0314 ... STA $0319                     ; the driver's vectors, as installDriver left them
//   wait: LDA $D012 CMP #$FA BNE wait                      ; the bottom border
//   LDA #$7F STA $DC0D STA $DD0D LDA $DC0D LDA $DD0D       ; masks off, anything pending dropped
//   LDA #<period STA $DC04 LDA #>period STA $DC05 LDA #$11 STA $DC0E
//   [LDA #$81 STA $DC0D]                                   ; CIA-speed songs and RSIDs
//   LDA #d011 STA $D011 LDA #d012 STA $D012 LDA #mask STA $D01A LDA #$FF STA $D019
//   JMP entry
//
// A real C64 arrives from the stub, interrupts off and CIA 1's timer running; the
// emulated one arrives as m6526_init leaves it. Both leave it in the state start()
// sets. The vectors are set here, behind the SEI, and not by the host's DMA, so an
// interrupt still pending cannot follow them into the driver before the prologue ran.
// The wait for raster line $FA does two things. The VIC reads the screen-off bit
// only at line $30, so a frame already past it keeps its badlines; from the bottom
// border, init runs into a frame with none. And the timers and init start at the
// same raster position on both machines, within the loop's 9 cycles, so a tune that
// times itself off the raster or a CIA timer starts from the same phase.
FLASHMEM uint16_t SidMachine::startNative(uint8_t song0, bool blank)
{
   if (!loaded_) return 0;
   begin(song0);
   const bool cia = ciaSpeed(song0);
   const uint16_t period = ntsc_ ? NTSC_TIMER : PAL_TIMER;
   const uint8_t d011 = (uint8_t)((tune_.rsid ? 0x9B : 0x1B) & (blank ? ~0x10 : 0xFF));
   const uint16_t base = (uint16_t)(driverPage_ << 8), at = (uint16_t)(base + NATIVE_START);
   uint8_t *p = mem_.ram + at;
   auto emit = [&](std::initializer_list<uint8_t> bytes) { for (uint8_t b : bytes) *p++ = b; };
   emit({0x78});
   for (uint16_t v = 0x0314; v < 0x031A; v++) emit({0xA9, mem_.ram[v], 0x8D, (uint8_t)v, (uint8_t)(v >> 8)});
   emit({0xAD, 0x12, 0xD0, 0xC9, 0xFA, 0xD0, 0xF9});
   emit({0xA9, 0x7F, 0x8D, 0x0D, 0xDC, 0x8D, 0x0D, 0xDD, 0xAD, 0x0D, 0xDC, 0xAD, 0x0D, 0xDD});
   emit({0xA9, (uint8_t)period, 0x8D, 0x04, 0xDC, 0xA9, (uint8_t)(period >> 8), 0x8D, 0x05, 0xDC, 0xA9, 0x11, 0x8D, 0x0E, 0xDC});
   if (cia) emit({0xA9, 0x81, 0x8D, 0x0D, 0xDC});
   emit({0xA9, d011, 0x8D, 0x11, 0xD0, 0xA9, (uint8_t)(tune_.rsid ? 0x37 : 0x00), 0x8D, 0x12, 0xD0});
   emit({0xA9, (uint8_t)(cia ? 0x00 : 0x01), 0x8D, 0x1A, 0xD0, 0xA9, 0xFF, 0x8D, 0x19, 0xD0});
   emit({0x4C, (uint8_t)base, (uint8_t)(base >> 8)});
   // The emulated machine enters the prologue as the host's jump enters it on the real one.
   if (realRoms_) enter(at);
   else
   {
      mem_.kernal[0x1FFC] = (uint8_t)at;
      mem_.kernal[0x1FFD] = (uint8_t)(at >> 8);
   }
   return at;
}

// ------------------------------------------------------------------ bus

uint8_t SidMachine::portIn(void *) { return 0x17; }
void SidMachine::portOut(uint8_t data, void *user) { static_cast<SidMachine *>(user)->cpuPort_ = data; }

SID_HOT uint8_t SidMachine::read(uint16_t a)
{
   const uint8_t bank = cpuPort_ & 7;
   if (a >= 0xE000) return (bank & 2) ? mem_.kernal[a - 0xE000] : mem_.ram[a];
   if (a >= 0xD000)
   {
      if ((bank & 3) == 0) return mem_.ram[a];
      if (!(bank & 4)) return 0;  // character ROM: nothing a tune needs
      return ioRead(a);
   }
   if (a >= 0xA000 && a < 0xC000 && (bank & 3) == 3) return mem_.basic[a - 0xA000];
   return mem_.ram[a];
}

SID_HOT void SidMachine::write(uint16_t a, uint8_t v)
{
   const uint8_t bank = cpuPort_ & 7;
   if (a >= 0xD000 && a < 0xE000 && (bank & 3) != 0 && (bank & 4)) ioWrite(a, v);
   else
   {
      if (mem_.ram[a] != v) loop_.dirty = true;
      mem_.ram[a] = v;
   }
}

static inline bool inSid(uint16_t base, uint16_t a) { return base && a >= base && a < base + 0x20; }

SID_HOT uint8_t SidMachine::ioRead(uint16_t a)
{
   if (a < 0xD400)
   {
      const uint8_t reg = a & 0x3F;
      if (flatIo) return reg < 0x2F ? vic_[reg] : 0xFF;
      switch (reg)
      {
         case 0x11: loopReadUntil(cycle_ + cyclesPerLine_ - lineCycle_); return (uint8_t)((vic_[0x11] & 0x7F) | ((line_ >> 1) & 0x80));
         case 0x12: loopReadUntil(cycle_ + cyclesPerLine_ - lineCycle_); return (uint8_t)line_;
         case 0x19: return (uint8_t)(vicIrq_ | 0x70 | ((vicIrq_ & vic_[0x1A] & 0x0F) ? 0x80 : 0));
         case 0x1A: return (uint8_t)(vic_[0x1A] | 0xF0);
         case 0x1E: case 0x1F: return 0;
         default: return reg < 0x2F ? vic_[reg] : 0xFF;
      }
   }
   if (a < 0xD800)
   {
      const uint8_t reg = a & 0x1F;
      if (inSid(sid2_, a) || inSid(sid3_, a)) return 0;  // no image kept for the extra chips yet
      if (flatIo) return sid_[reg];                     // the read-only registers too: what a flat memory answers
      if (reg == 0x1B || reg == 0x1C)
      {
         if (fixedReads) return reg == 0x1B ? 3 : 0;
         loopReadUntil(cycle_);   // the oscillator and envelope move every cycle
         return reg == 0x1B ? synth_.osc3(cycle_) : synth_.env3(cycle_);
      }
      return sid_[reg];
   }
   if (a < 0xDC00) return mem_.color[a & 0x3FF] & 0x0F;
   if (a < 0xDE00)
   {
      if (flatIo) return ciaImage_[(a >> 8) & 1][a & 0x0F];
      if ((a & 0x0F) >= M6526_REG_TALO && (a & 0x0F) <= M6526_REG_TODHR) loopReadUntil(cycle_);  // timers and TOD count
      ciaSel_ = (uint8_t)(1 + ((a >> 8) & 1));  // the CIA tick supplies the byte
      return 0;
   }
   return 0;
}

void SidMachine::record(uint16_t a, uint8_t v)
{
   if (writes_ && writeCount_ < writeCap_) writes_[writeCount_++] = SidWrite{cycle_, a, v};
   else writeOverflow_ = true;
}

SID_HOT void SidMachine::ioWrite(uint16_t a, uint8_t v)
{
   if (a < 0xD400)
   {
      const uint8_t reg = a & 0x3F;
      if (reg == 0x19)
      {
         if (vicIrq_ & v) loop_.dirty = true;
         vicIrq_ &= (uint8_t)~v;
         return;
      }
      if (vic_[reg] != v) loop_.dirty = true;
      const uint8_t old = vic_[reg];
      vic_[reg] = v;
      if (reg == 0x11 || reg == 0x12) rasterCmp_ = (uint16_t)(vic_[0x12] | ((vic_[0x11] & 0x80) << 1));
      if (reg == 0x11) vicBadline();
      else if (reg == 0x15 || reg == 0x17 || (reg < 0x10 && (reg & 1))) vicSprites(reg, old);
      return;
   }
   if (a < 0xD800)
   {
      loop_.dirty = true;
      // The SID answers every $20 bytes of $D400-$D7FF; tunes do write through the mirrors.
      if (!inSid(sid2_, a) && !inSid(sid3_, a))
      {
         sid_[a & 0x1F] = v;
         synth_.write(a & 0x1F, v, cycle_);
         if (a >= 0xD420) mirrorWrites_++;
      }
      record(a, v);
      return;
   }
   if (a < 0xDC00)
   {
      if (mem_.color[a & 0x3FF] != (v & 0x0F)) loop_.dirty = true;
      mem_.color[a & 0x3FF] = v & 0x0F;
      return;
   }
   if (a < 0xDE00)
   {
      // Only an ICR write that leaves the mask as it is, with nothing pending, changes nothing.
      const m6526_int_t &i = ((a >> 8) & 1) ? cia2_.intr : cia1_.intr;
      const uint8_t mask = (v & 0x80) ? (uint8_t)(i.imr1 | (v & 0x1F)) : (uint8_t)(i.imr1 & ~v & 0x1F);
      if ((a & 0x0F) != M6526_REG_ICR || mask != i.imr1 || i.imr != i.imr1 || (i.icr & i.imr1 & 0x1F)) loop_.dirty = true;
      ciaImage_[(a >> 8) & 1][a & 0x0F] = v;
      ciaSel_ = (uint8_t)(1 + ((a >> 8) & 1));
      return;
   }
   loop_.dirty = true;
   // The driver's marker store is told from a tune's own write to the same address by
   // where it comes from: a second or third SID can sit at $DFE0-$DFFF.
   if (a == DRIVER_MARKER && (cpu_.PC >> 8) == driverPage_)
   {
      playCalls_++;
      if (recordMarker) record(a, v);
      return;
   }
   if (inSid(sid2_, a) || inSid(sid3_, a)) record(a, v);
}

// ------------------------------------------------------------------ clock

// A badline's character fetches. The VIC pulls BA low for cycles 12-54 of the line, and the 6510
// stops at its first read from then on: the cycle's access is repeated until BA rises, while up to
// three writes still go through. A repeated read changes no chip, in cycles 12-14 either, where the
// 6510 still drives the bus: screen-on captures of digi players whose NMI handler acknowledges with
// INC $DD0D play on when that read is held there, so the CIA's flags wait for the read that
// completes. From cycle 15 the VIC holds the bus. The emulated line starts at cycle 1, where the
// raster interrupt latches, so cycle n is lineCycle_ n - 1. ba_ holds a line's BA-low cycles, a
// badline's and the sprite fetches' (see spriteEvent).
static constexpr uint16_t BaFrom = 11, BaCycles = 43;
static constexpr uint32_t BadBits0 = ~0u << BaFrom, BadBits1 = (1u << (BaFrom + BaCycles - 32)) - 1;

SID_HOT void SidMachine::tick()
{
   pins_ = m6502_tick(&cpu_, pins_);
   const uint16_t addr = M6502_GET_ADDR(pins_);
   const bool rw = pins_ & M6502_RW;
   ciaSel_ = 0;
   // Laid out for the common cycle, on a line with no BA-low cycle, so it does not branch around the
   // held path.
   const bool ba = __builtin_expect(baLine_, 0) && ((ba_[lineCycle_ >> 5] >> (lineCycle_ & 31)) & 1);
   if (ba && rw) {}
   else if (addr < 2)
   {
      // The port registers, through the 6510 model; with flatIo a read answers what
      // was last stored there, as a flat memory does ($00 reads $00, not the DDR's $2F).
      if (!rw)
      {
         if (portImage_[addr] != M6502_GET_DATA(pins_)) loop_.dirty = true;
         portImage_[addr] = M6502_GET_DATA(pins_);
      }
      else if ((cpu_.PC >> 8) != driverPage_) portReads_++;
      pins_ = m6510_iorq(&cpu_, pins_);
      if (rw && flatIo) { M6502_SET_DATA(pins_, portImage_[addr]); }
   }
   else if (rw) { M6502_SET_DATA(pins_, read(addr)); }
   else write(addr, M6502_GET_DATA(pins_));
   const bool logRead = reads_ && rw && !ba &&
                        (addr < 2 || (addr >= 0xD000 && addr < 0xE000 && (cpuPort_ & 7) != 0 && (cpuPort_ & 4)));

   // The CIA addressed this cycle ticks and sees the bus; the other ticks unless it is left
   // untouched (tickCia).
   // CIA 1's ports read as all ones: no key held, no joystick. CIA 2's port A reads the serial
   // bus's clock and data lines in bits 6 and 7, which only the C64 drives: a 1 in bit 4 or 5,
   // or an input pin, pulls its line low. After IOINIT $DD00 reads $97, as on a C64. The pins
   // matter only to a read, which the CIA answers from the same tick, so only then are they set.
   if (ciaSel_ == 1 || (int32_t)(cycle_ - lazy_[0].until) >= 0) tickCia(cia1_, lazy_[0], ciaSel_ == 1 ? M6526_CS : 0, 0xFF);
   if (ciaSel_ == 2)
   {
      const uint8_t serial = (uint8_t)(cia2_.pa.reg | ~cia2_.pa.ddr);
      tickCia(cia2_, lazy_[1], M6526_CS, (uint8_t)(0x3F | ((serial & 0x10) ? 0 : 0x40) | ((serial & 0x20) ? 0 : 0x80)));
   }
   else if ((int32_t)(cycle_ - lazy_[1].until) >= 0) tickCia(cia2_, lazy_[1], 0, 0xFF);
   if (rw && ciaSel_)
   {
      const uint8_t d = M6526_GET_DATA(ciaSel_ == 1 ? cia1_.pins : cia2_.pins);
      M6502_SET_DATA(pins_, d);
      if ((addr & 0x0F) == M6526_REG_ICR && d) loop_.dirty = true;   // the read cleared what it returned
   }
   if (looping_ && (cia1_.ta.t_out || cia1_.tb.t_out || cia2_.ta.t_out || cia2_.tb.t_out)) loop_.dirty = true;
   if (logRead)
   {
      if (readCount_ < readCap_) reads_[readCount_++] = SidRead{cycle_, cpu_.PC, addr, M6502_GET_DATA(pins_)};
      loopReadUntil(cycle_);   // a skipped iteration would leave its reads out of the log
   }

   // VIC: the raster counter, its interrupt, the badlines and the sprite fetches.
   if (++lineCycle_ >= vicNext_) vicEvent();

   const bool irq = lazy_[0].irq || (vicIrq_ & vic_[0x1A] & 0x0F);
   const bool nmi = lazy_[1].irq;
   const uint64_t lines = (irq ? M6502_IRQ : 0) | (nmi ? M6502_NMI : 0);
   if (looping_ && ((pins_ ^ lines) & (M6502_IRQ | M6502_NMI))) loop_.dirty = true;
   pins_ = (pins_ & ~(M6502_IRQ | M6502_NMI | M6502_RDY)) | lines | (ba ? M6502_RDY : 0);
   cycle_++;
}

// The line's end, or a sprite event in it (see spriteEvent).
void SidMachine::vicEvent()
{
   if (lineCycle_ >= cyclesPerLine_) vicLineStart();
   else spriteEvent();
   vicNext_ = nextVicEvent();
}

// The cycles from the sprite check (lineCycle_ cpl - SprTail) to the line's end; the fetch windows
// that start there end in the next line's first cycles.
static constexpr uint16_t SprTail = 9;

void SidMachine::vicLineStart()
{
   lineCycle_ = 0;
   if (++line_ >= linesPerFrame_) line_ = 0;
   if (line_ == rasterCmp_) { vicIrq_ |= 1; loop_.dirty = true; }
   if (line_ == 0xF8) denLatch_ = false;
   ba_[0] = sprites_.fetch ? spriteWindows(sprites_.fetch) >> SprTail : 0;
   ba_[1] = ba_[2] = 0;
   sprites_.fetch = 0;
   vicBadline();
}

// At a line's start or a $D011 write: whether this line is a badline. The VIC looks at the screen-on
// bit in line $30 only; a frame that had it then keeps its badlines to line $F7.
void SidMachine::vicBadline()
{
   if (line_ == 0x30 && (vic_[0x11] & 0x10)) denLatch_ = true;
   if (badlines && denLatch_ && line_ >= 0x30 && line_ < 0xF8 && (line_ & 7) == (vic_[0x11] & 7)) { ba_[0] |= BadBits0; ba_[1] |= BadBits1; }
   else { ba_[0] &= ~BadBits0; ba_[1] &= ~BadBits1; }
   baLine_ = (ba_[0] | ba_[1] | ba_[2]) != 0;
}

// ------------------------------------------------------------------ sprites
//
// The VIC fetches an enabled sprite's data on every line it covers and holds the 6510 for it as on
// a badline: sprite n's fetches take cycle cpl - 5 + 2n and the next (on the 6569, 58-59 for sprite
// 0 up to 62-63 for sprite 2, then 1-2 for sprite 3 up to 9-10 for sprite 7 on the next line), and
// BA falls three cycles before them, so each takes up to five of the CPU's cycles and sprites
// fetched in a row share their lead. Which sprites fetch follows the VIC's DMA rules (C. Bauer, "The
// MOS 6567/6569 video controller (VIC-II)", 3.8.1): in cycles 55 and 56 a sprite whose $D015 bit is
// set and whose Y equals the raster's low byte turns DMA on, MCBASE 0 and its flip-flop set (rule
// 2); in cycle 56 an expanded sprite's flip-flop toggles (3); the fetches step MC three past MCBASE
// (4, 5); in cycle 16 MCBASE takes MC where the flip-flop is set, and DMA ends at 63 (7), so a
// sprite fetches on 21 lines, 42 expanded. The article gives these cycles for the 6569 only; the
// 6567R8's are taken at the same place before its sprite fetches, which come two cycles later. No
// rule looks at the screen-on bit or the border. An event at cycle k runs when lineCycle_ reaches
// k - 1, before that cycle's access: the VIC's half of a cycle comes before the CPU's.
static constexpr uint16_t SprMcbaseAt = 15;   // cycle 16

FLASHMEM uint32_t SidMachine::spriteWindows(uint8_t fetch)
{
   uint32_t bits = 0;
   for (uint8_t m = fetch; m; m &= (uint8_t)(m - 1)) bits |= 0x1Fu << (2 * __builtin_ctz(m));
   return bits;
}

// Cycle 16: rule 7, or 7a's MCBASE for a $D017 bit cleared in cycle 15.
FLASHMEM void SidMachine::spriteMcbase(Sprites &s)
{
   for (uint8_t m = s.dma; m; m &= (uint8_t)(m - 1))
   {
      const int n = __builtin_ctz(m);
      const uint8_t bit = (uint8_t)(1 << n);
      if (s.crunch & bit) s.mcbase[n] = (uint8_t)((0x2A & (s.mcbase[n] & s.mc[n])) | (0x15 & (s.mcbase[n] | s.mc[n])));
      else if (s.ff & bit) s.mcbase[n] = s.mc[n];
      if (s.mcbase[n] == 63) s.dma &= (uint8_t)~bit;
   }
   s.crunch = 0;
}

// Cycles 55 and 56: rule 2.
FLASHMEM void SidMachine::spriteCheck(Sprites &s, const uint8_t *vic, uint8_t rasterLow)
{
   uint8_t on = 0;
   for (uint8_t m = (uint8_t)(vic[0x15] & ~s.dma); m; m &= (uint8_t)(m - 1))
   {
      const int n = __builtin_ctz(m);
      if (vic[1 + 2 * n] != rasterLow) continue;
      on |= (uint8_t)(1 << n);
      s.mcbase[n] = 0;
   }
   s.dma |= on;
   s.ff |= on;
}

// Cycle 56 on: rule 3, and the line's fetches (rules 4 and 5).
FLASHMEM void SidMachine::spriteFetch(Sprites &s, uint8_t d017)
{
   s.ff ^= (uint8_t)(s.dma & d017);
   for (uint8_t m = s.dma; m; m &= (uint8_t)(m - 1))
   {
      const int n = __builtin_ctz(m);
      s.mc[n] = (uint8_t)((s.mcbase[n] + 3) & 63);
   }
   s.fetch = s.dma;
}

// The fetch windows from the check to the line's end, of the sprites with DMA on. Set from cycle 16:
// no sprite's DMA ends between it and the check, and one the check turns on adds its own there.
FLASHMEM void SidMachine::spriteTail()
{
   if (!sprites_.dma) return;
   const uint16_t check = (uint16_t)(cyclesPerLine_ - SprTail);
   const uint32_t tail = spriteWindows(sprites_.dma) & ((1u << SprTail) - 1), at = check & 31u;
   ba_[check >> 5] |= tail << at;
   if (at + SprTail > 32) ba_[(check >> 5) + 1] |= tail >> (32 - at);
   baLine_ = true;
}

FLASHMEM void SidMachine::spriteEvent()
{
   const uint16_t check = (uint16_t)(cyclesPerLine_ - SprTail);
   if (lineCycle_ == SprMcbaseAt) { spriteMcbase(sprites_); spriteTail(); return; }
   if (lineCycle_ != check && lineCycle_ != check + 1) return;
   spriteCheck(sprites_, vic_, (uint8_t)line_);
   if (lineCycle_ == check + 1) spriteFetch(sprites_, vic_[0x17]);
   spriteTail();
}

// A write to $D015, $D017 or a sprite's Y.
FLASHMEM void SidMachine::vicSprites(uint8_t reg, uint8_t old)
{
   if (!spriteDma) return;
   if (reg == 0x17)
   {
      const uint8_t cleared = (uint8_t)(old & ~vic_[0x17]);
      if (lineCycle_ == SprMcbaseAt - 1) sprites_.crunch |= (uint8_t)(cleared & ~sprites_.ff & sprites_.dma);
      sprites_.ff |= cleared;
   }
   vicNext_ = nextVicEvent();
}

// Whether the check finds a sprite to turn on in this line, with the registers as they are.
bool SidMachine::spriteMatchLine() const
{
   for (uint8_t m = (uint8_t)(vic_[0x15] & ~sprites_.dma); m; m &= (uint8_t)(m - 1))
      if (vic_[1 + 2 * __builtin_ctz(m)] == (uint8_t)line_) return true;
   return false;
}

// The lineCycle_ of the next VIC event in this line, or its end. The checks run only in a line where
// one can turn a sprite on (a register write works this out again), the fetch step only with DMA on.
uint16_t SidMachine::nextVicEvent() const
{
   if (spriteDma)
   {
      const uint16_t check = (uint16_t)(cyclesPerLine_ - SprTail);
      if (sprites_.dma && lineCycle_ < SprMcbaseAt) return SprMcbaseAt;
      if (lineCycle_ <= check)
      {
         if (spriteMatchLine()) return lineCycle_ < check ? check : (uint16_t)(check + 1);
         if (sprites_.dma) return (uint16_t)(check + 1);
      }
   }
   return (uint16_t)cyclesPerLine_;
}

// The first line from 'from' (counted from this frame's start, so it may be in the next frame) whose
// low byte is y.
static uint32_t lineFor(uint32_t from, uint8_t y, uint32_t lines)
{
   const uint32_t f = from % lines, at = f <= y ? y : (y + 256u < lines && f <= y + 256u) ? y + 256u : y + lines;
   return from - f + at;
}

// With no sprite's DMA on: the cycles from this one to the next check that turns one on, ~0 if none
// can. The check runs as lineCycle_ reaches cpl - SprTail.
FLASHMEM uint32_t SidMachine::spriteMatchIn() const
{
   const uint32_t check = cyclesPerLine_ - SprTail, from = line_ + (lineCycle_ < check ? 0u : 1u);
   uint32_t best = ~0u;
   for (uint8_t m = vic_[0x15]; m; m &= (uint8_t)(m - 1))
   {
      const uint32_t at = lineFor(from, vic_[1 + 2 * __builtin_ctz(m)], linesPerFrame_);
      if (at < best) best = at;
   }
   return best == ~0u ? best : (best - line_) * cyclesPerLine_ + check - lineCycle_;
}

// The first set bit of ba_ from bit c, or -1.
static int firstBa(const uint32_t *ba, uint32_t c)
{
   for (uint32_t i = c >> 5; i < 3; i++)
   {
      const uint32_t w = i == (c >> 5) ? ba[i] & (~0u << (c & 31)) : ba[i];
      if (w) return (int)((i << 5) + (uint32_t)__builtin_ctz(w));
   }
   return -1;
}

// The cycles from this one, at most limit, before the first one a sprite fetch holds BA low in.
// Followed on a copy of the sprites' state, line by line while one's DMA is on, else to the next
// line whose low byte is an enabled sprite's Y: in a skip no register changes.
FLASHMEM uint32_t SidMachine::spriteFree(uint32_t limit) const
{
   const uint32_t cpl = cyclesPerLine_, check = cpl - SprTail, c = lineCycle_;
   const int first = firstBa(ba_, c);
   // Before the check, a window it turns on can come before the tail windows already set.
   if (first >= 0 && (c >= check || (uint32_t)first < check)) return (uint32_t)first - c < limit ? (uint32_t)first - c : limit;
   Sprites s = sprites_;
   uint32_t line = line_;
   int32_t base = -(int32_t)c;   // the offset of 'line''s cycle 0 from this cycle
   for (bool later = false;; later = true)
   {
      if (later)
      {
         if (!s.dma)
         {
            uint32_t next = ~0u;
            for (uint8_t m = vic_[0x15]; m; m &= (uint8_t)(m - 1))
            {
               const uint32_t at = lineFor(line, vic_[1 + 2 * __builtin_ctz(m)], linesPerFrame_);
               if (at < next) next = at;
            }
            if (next == ~0u) return limit;
            base += (int32_t)((next - line) * cpl);
            line = next;
            if (base >= (int32_t)limit) return limit;
         }
         spriteMcbase(s);
         spriteCheck(s, vic_, (uint8_t)(line % linesPerFrame_));
         spriteFetch(s, vic_[0x17]);
      }
      else if (c <= check)
      {
         if (c < SprMcbaseAt) spriteMcbase(s);
         spriteCheck(s, vic_, (uint8_t)line);
         spriteFetch(s, vic_[0x17]);
      }
      if (s.fetch)
      {
         // The group's windows that are still to come, from bit r on: base + check + r >= 0.
         uint32_t windows = spriteWindows(s.fetch);
         const int32_t from = -(base + (int32_t)check);
         if (from > 0) windows = from < 32 ? windows & (~0u << from) : 0;
         if (windows)
         {
            const uint32_t at = (uint32_t)(base + (int32_t)check) + (uint32_t)__builtin_ctz(windows);
            return at < limit ? at : limit;
         }
      }
      base += (int32_t)cpl;
      line++;
      if (base >= (int32_t)limit) return limit;
   }
}

// ------------------------------------------------------------------ idle fast-forward
//
// Between play calls the 6502 sits in the driver's JMP idle, which leaves the CPU in the
// same state every 3 cycles and touches nothing but its own three bytes. While the CIAs only
// count and the raster counter only advances, those cycles can be added up instead of ticked.
// The skip stops IdleMargin cycles short of the next event (a timer underflow, the raster
// compare line, the end of the frame), so the event itself is ticked as before and every SID
// write keeps the cycle it had. An interrupt line the CPU will not act on holds still too: an
// IRQ under SEI, or an NMI whose edge was already taken, stays asserted until the tune
// acknowledges it ($DC0D, $DD0D or $D019).
//
// A loop of the tune's own is skipped the same way once it is seen to repeat. An iteration that
// changed no memory or chip state, saw no underflow, raster latch or interrupt line move, and came
// back to the loop's top with the same registers in as many cycles as the one before, starts and
// ends in the same state, so the next one does the same: whole iterations are skipped up to the
// next event, or up to the cycle an I/O value the iteration read changes ($D011/$D012 at the end
// of the line; a CIA timer, TOD, OSC3 or ENV3 at once, so a loop that reads them is ticked).
//
// A counted loop is skipped the same way, only its count moving: an iteration that changed nothing
// but the register DEX, DEY, INX or INY steps right before the BNE, BPL or BMI back to the top, and
// N/Z with it. Its body must run straight through and leave that register and N/Z alone (a scan of
// its opcodes says so), so every iteration does the same whatever the count; the skip stops at the
// iteration whose branch falls through. The plain delay, that count and branch alone, needs no
// iteration seen first and is skipped wherever the CPU meets it, inside a play call too. A counted
// loop with a body starts the loop following at its branch, however soon after the idle: a play
// call that shifts or waits in one is often shorter than LoopAfter.
// Following a loop costs time on every fetch and cycle, so it starts only once the CPU has stayed
// away from the driver's idle for LoopAfter cycles: a play call shorter than that never pays for
// it. Over HVSC, 5000 loses the fewest skips of the values tried (2000 picks up a play call's
// inner loop and holds it past the wait that follows; 20000 misses waits inside play calls).

static constexpr uint32_t IdleMargin = 8;
static constexpr uint32_t LoopAfter = 5000;

// What a counted loop's scan needs of each opcode: its length, whether it reads or writes X or Y
// (indexing included), and whether it cannot be in a counted loop's body at all: a branch, jump,
// call or return, BRK, PHP and PLP (the flags whole), CLI and SEI, and every undocumented opcode.
enum : uint8_t { OpLen = 3, OpX = 4, OpY = 8, OpBad = 16 };

static constexpr uint8_t opInfo(uint8_t op)
{
   const uint8_t a = op >> 5, b = (op >> 2) & 7;
   switch (op & 3)
   {
      case 1:   // ORA AND EOR ADC STA LDA CMP SBC
         if (op == 0x89) return OpBad;
         switch (b)
         {
            case 0: case 5: return 2 | OpX;   // (zp,X), zp,X
            case 1: case 2: return 2;
            case 3: return 3;
            case 4: return 2 | OpY;           // (zp),Y
            case 6: return 3 | OpY;
            default: return 3 | OpX;
         }
      case 2:   // ASL ROL LSR ROR STX LDX DEC INC, and the implied ops in their columns
      {
         const bool xOp = a == 4 || a == 5;   // STX, LDX: their indexed modes use Y
         const uint8_t reg = xOp ? OpX : 0, index = xOp ? OpY : OpX;
         switch (b)
         {
            case 0: return op == 0xA2 ? 2 | OpX : OpBad;        // LDX #
            case 1: return 2 | reg;
            case 2: return (a >= 4 && a <= 6) ? 1 | OpX : 1;     // TXA TAX DEX; ASL A ... NOP
            case 3: return 3 | reg;
            case 5: return 2 | reg | index;
            case 6: return xOp ? 1 | OpX : OpBad;               // TXS TSX
            case 7: return op == 0x9E ? OpBad : 3 | reg | index;
            default: return OpBad;
         }
      }
      case 0:
      {
         const uint8_t reg = a == 7 ? OpX : (a >= 4 ? OpY : 0);  // CPX; STY LDY CPY
         switch (b)
         {
            case 0: return a >= 5 ? 2 | reg : OpBad;             // LDY CPY CPX #; BRK JSR RTI RTS
            case 1: return (a == 1 || a >= 4) ? 2 | reg : OpBad; // BIT, STY LDY CPY CPX zp
            case 2:                                              // PHP PLP PHA PLA DEY TAY INY INX
               return a <= 1 ? OpBad : a <= 3 ? 1 : a == 7 ? 1 | OpX : 1 | OpY;
            case 3: return (a == 1 || a >= 4) ? 3 | reg : OpBad; // BIT, STY LDY CPY CPX abs; JMP
            case 5: return (a == 4 || a == 5) ? 2 | OpY | OpX : OpBad;  // STY LDY zp,X
            case 6: return (a == 2 || a == 3) ? OpBad : a == 4 ? 1 | OpY : 1;  // CLC SEC CLI SEI TYA CLV CLD SED
            case 7: return a == 5 ? 3 | OpY | OpX : OpBad;      // LDY abs,X
            default: return OpBad;                               // branches
         }
      }
      default: return OpBad;
   }
}

static constexpr struct OpTable
{
   uint8_t info[256];
   constexpr OpTable() : info()
   {
      for (unsigned op = 0; op < 256; op++) info[op] = opInfo((uint8_t)op);
   }
} Ops{};

static constexpr bool isCount(uint8_t op) { return op == 0xCA || op == 0x88 || op == 0xE8 || op == 0xC8; }  // DEX DEY INX INY
static constexpr bool isLoopBranch(uint8_t op) { return op == 0xD0 || op == 0x10 || op == 0x30; }          // BNE BPL BMI

static bool branchTaken(uint8_t branchOp, uint8_t v)
{
   return branchOp == 0xD0 ? v != 0 : branchOp == 0x10 ? !(v & 0x80) : (v & 0x80);
}

// A timer that only counts or only sits: no load, underflow or start/stop in its pipeline.
// running says which of the two it is.
static bool timerSteady(const m6526_timer_t &t, bool counts, bool &running)
{
   if (t.t_out || t.t_load || M6526_FORCE_LOAD(t.cr) || ((t.pip >> M6526_PIP_TIMER_LOAD) & 0xFF)) return false;
   running = M6526_TIMER_STARTED(t.cr) && counts;
   return (t.pip & 0xFF) == (running ? 0x03u : 0x00u);
}

// Narrows span to the cycles this CIA can be advanced without ticking; false if it cannot be.
static bool ciaSpan(const m6526_t &c, uint32_t &span)
{
   const m6526_int_t &i = c.intr;
   if (i.imr != i.imr1) return false;
   // A held interrupt: its flag re-enters the pipeline every cycle, so pip and ir_now keep
   // the same values until the ICR is read.
   if (i.irq ? !(i.icr & i.imr1 & 0x1F) || i.pip != 1 || !i.ir_now
             : i.pip || i.ir_now || (i.icr & i.imr1 & 0x1F)) return false;
   bool ta, tb;
   // Timer B counting timer A underflows sits still while A does not underflow.
   if (!timerSteady(c.ta, M6526_TA_INMODE_PHI2(c.ta.cr), ta) || !timerSteady(c.tb, M6526_TB_INMODE_PHI2(c.tb.cr), tb)) return false;
   for (const m6526_timer_t *t : {ta ? &c.ta : nullptr, tb ? &c.tb : nullptr})
   {
      if (!t) continue;
      const uint32_t until = t->counter ? t->counter : 0x10000;  // ticks to the underflow
      if (until <= IdleMargin) return false;
      if (until - IdleMargin < span) span = until - IdleMargin;
   }
   return true;
}

// No interrupt about to be taken: nothing in the CPU's pipelines, and an asserted line is one the
// CPU will not act on.
bool SidMachine::linesQuiet() const
{
   if (cpu_.irq_pip || cpu_.nmi_pip || cpu_.brk_flags) return false;
   if ((pins_ & M6502_IRQ) && !(cpu_.P & M6502_IF)) return false;
   if ((pins_ & M6502_NMI) && !(cpu_.PINS & M6502_NMI)) return false;  // an edge the CPU has not seen yet
   return true;
}

// The cycles from here, at most limit, that end IdleMargin short of the next event; 0 when a chip
// is in a state the skip cannot carry forward.
uint32_t SidMachine::eventSpan(uint32_t limit)
{
   catchUp();
   uint32_t span = limit;
   if (!ciaSpan(cia1_, span) || !ciaSpan(cia2_, span)) return 0;
   if (todAlarmArmed())
   {
      const uint32_t until = todNext_ - cycle_;
      if ((int32_t)until <= (int32_t)IdleMargin) return 0;
      if (until - IdleMargin < span) span = until - IdleMargin;
   }
   if (rasterCmp_ < linesPerFrame_)
   {
      // The tick that ends a line starts the next one; the one that starts the compare line latches the interrupt.
      const uint32_t lines = (rasterCmp_ + linesPerFrame_ - line_ - 1) % linesPerFrame_;
      const uint32_t until = cyclesPerLine_ - lineCycle_ + lines * cyclesPerLine_;
      if (until <= IdleMargin) return 0;
      if (until - IdleMargin < span) span = until - IdleMargin;
   }
   return span;
}

// The first badline window, as offsets from this cycle, that ends after offset 'after': its BA-low
// cycles are [start, end). False if none comes while $D011 holds still, as it does in a skip: the
// rest of this frame has the badlines its line $30 gave it, the frames after it those of $D011.
bool SidMachine::baWindow(uint32_t after, int32_t &start, uint32_t &end) const
{
   const uint8_t d011 = vic_[0x11];
   if (!badlines || !((d011 & 0x10) || denLatch_)) return false;
   const uint32_t lines = linesPerFrame_;
   uint32_t at = line_ + (lineCycle_ + after) / cyclesPerLine_;   // the line to look from, counted from this frame's start
   for (uint32_t frame = at / lines, last = frame + 1; frame <= last; frame++, at = frame * lines)
   {
      const bool den = frame == 0 && line_ >= 0x30 ? denLatch_ : (d011 & 0x10) != 0;
      uint32_t line = at - frame * lines < 0x30 ? 0x30 : at - frame * lines;
      for (line += (uint32_t)((d011 & 7) - line) & 7; den && line < 0xF8; line += 8)
      {
         start = (int32_t)((frame * lines + line - line_) * cyclesPerLine_ + BaFrom) - (int32_t)lineCycle_;
         end = (uint32_t)(start + (int32_t)BaCycles);
         if ((int32_t)end > (int32_t)after) return true;
      }
   }
   return false;
}

// Cycles from this one, at most limit, before the next one with BA low.
uint32_t SidMachine::baFree(uint32_t limit) const
{
   int32_t start;
   uint32_t end;
   const uint32_t free = !baWindow(0, start, end) || start >= (int32_t)limit ? limit : start > 0 ? (uint32_t)start : 0;
   return free && spritesArmed() ? spriteFree(free) : free;
}

// The run of set bits in ba_ from bit c.
static uint32_t baRun(const uint32_t *ba, uint32_t c)
{
   uint32_t run = 0;
   while (c < 96)
   {
      const uint32_t shift = c & 31, room = 32 - shift, bits = ba[c >> 5] >> shift;
      const uint32_t ones = ~bits ? (uint32_t)__builtin_ctz(~bits) : 32, n = ones < room ? ones : room;
      run += n;
      c += n;
      if (n < room) break;
   }
   return run;
}

// From a cycle the held CPU waits in: the BA-low cycles left in its run in this line, which the CPU,
// held, spends doing nothing (see tick); its read reaches no chip until the cycle after them. The
// RDY that holds it into that cycle stays set across the skip.
uint32_t SidMachine::stallSpan(uint32_t limit)
{
   if (!baLine_ || !linesQuiet()) return 0;
   const uint32_t left = baRun(ba_, lineCycle_);
   return left ? eventSpan(left < limit ? left : limit) : 0;
}

// At the fetch of the driver's JMP idle: the cycles that can be skipped. JMP idle only reads, so in
// a badline's window every cycle is a stall, and the CPU's place in the loop moves by the cycles
// outside them. The skip ends where those are a multiple of the JMP's 3 and the cycle before is not
// in a window, so the CPU is at the same fetch, which it does not repeat. With sprites on, the skip
// ends before the next BA-low cycle instead.
uint32_t SidMachine::idleSpan(uint32_t limit)
{
   if (!linesQuiet()) return 0;
   if (spritesArmed())
   {
      const uint32_t t = baFree(eventSpan(limit));
      return t - t % 3;
   }
   uint32_t t = eventSpan(limit);
   for (int tries = 0; tries < 6 && t; tries++)
   {
      uint32_t stalled = 0, after = 0, end;
      int32_t start;
      bool inside = false;
      while (baWindow(after, start, end) && start < (int32_t)t)
      {
         if (end >= t) { t = start > 0 ? (uint32_t)start : 0; inside = true; break; }
         stalled += end - (start > 0 ? (uint32_t)start : 0);
         after = end;
      }
      if (inside) continue;
      const uint32_t off = (t - stalled) % 3;
      if (!off) return t;
      t -= off;
   }
   return 0;
}

void SidMachine::loopVisit(bool quiet)
{
   LoopTrack &t = loop_;
   t.at = cycle_;
   t.held = held_;
   t.a = cpu_.A; t.x = cpu_.X; t.y = cpu_.Y; t.s = cpu_.S; t.p = cpu_.P;
   t.quiet = quiet;
   t.dirty = false;
   t.ioUntil = cycle_ + 0x40000000u;   // no read yet: no bound short of the event's
}

// At any other instruction fetch, from the one at 'from': follows the loop the CPU may be in, and
// at its top returns the cycles of the whole iterations that can be skipped (and skips them).
uint32_t SidMachine::loopSpan(uint16_t pc, uint16_t from, uint32_t limit)
{
   LoopTrack &t = loop_;
   if (pc != t.pc)
   {
      // A jump back by less than 128 bytes names a new top, unless the current one was visited in
      // the last 256 cycles: an inner loop keeps it against its outer loop and its calls.
      if (pc <= from && from - pc < 128 && (t.pc == 0xFFFF || cycle_ - t.at > 256))
      {
         t.pc = pc;
         t.period = 0;
         t.scanned = false;
         loopVisit(linesQuiet());
      }
      return 0;
   }
   if (cycle_ == t.at) return 0;   // back at the top straight after a skip: this fetch is ticked
   // A held cycle repeats a read, so an iteration a badline stalled did the same work as one it did not.
   const uint32_t period = cycle_ - t.at - (held_ - t.held);
   const bool quiet = linesQuiet();
   uint32_t skip = 0;
   if (t.dirty) t.scanned = false;
   if (!t.dirty && quiet && t.quiet && period == t.period && period <= 128 &&
       cpu_.A == t.a && cpu_.S == t.s && !((cpu_.P ^ t.p) & ~(M6502_NF | M6502_ZF)))
   {
      const bool steady = cpu_.X == t.x && cpu_.Y == t.y && cpu_.P == t.p;
      if (!steady && (!t.scanned || t.scanFrom != from))
      {
         if (!countedLoop(t.pc, from, t.count, t.branch)) t.count = 0;
         t.scanned = true;
         t.scanFrom = from;
      }
      // The count stepped once, by the count op, and the other index register not at all.
      const bool counted = !steady && t.count &&
         ((t.count == 0xCA || t.count == 0xE8)
            ? cpu_.Y == t.y && (uint8_t)(cpu_.X - t.x) == (t.count == 0xE8 ? 1 : 0xFF)
            : cpu_.X == t.x && (uint8_t)(cpu_.Y - t.y) == (t.count == 0xC8 ? 1 : 0xFF));
      if (steady || counted)
      {
         uint32_t span = baFree(eventSpan(limit));
         const int32_t io = (int32_t)(t.ioUntil - cycle_);
         if (io <= 0) span = 0;
         else if ((uint32_t)io < span) span = (uint32_t)io;
         const uint32_t k = steady ? span / period : countOn(t.count, t.branch, span / period);
         skip = k * period;
         if (skip) skipCycles(skip);
      }
   }
   t.period = period;
   loopVisit(quiet);
   return skip;
}

// The byte the CPU fetches at a, for reading code without touching the bus; false where a fetch
// would reach the CPU port or I/O.
bool SidMachine::codeByte(uint16_t a, uint8_t &op) const
{
   const uint8_t bank = cpuPort_ & 7;
   if (a < 2) return false;
   if (a >= 0xE000) op = (bank & 2) ? mem_.kernal[a - 0xE000] : mem_.ram[a];
   else if (a >= 0xD000)
   {
      if ((bank & 3) != 0) return false;
      op = mem_.ram[a];
   }
   else op = (a >= 0xA000 && a < 0xC000 && (bank & 3) == 3) ? mem_.basic[a - 0xA000] : mem_.ram[a];
   return true;
}

// A tune can copy its own code over the driver's page and run it there, so the idle address is
// the idle loop only while it still holds the driver's JMP to itself.
bool SidMachine::idleIntact() const
{
   uint8_t op, lo, hi;
   return codeByte(idleAddr_, op) && op == 0x4C && codeByte((uint16_t)(idleAddr_ + 1), lo) && codeByte((uint16_t)(idleAddr_ + 2), hi) &&
          (uint16_t)(lo | hi << 8) == idleAddr_;
}

// Whether the loop from top to the branch at 'branch' is a counted one (see above), and if so its
// count op and branch.
FLASHMEM bool SidMachine::countedLoop(uint16_t top, uint16_t branch, uint8_t &count, uint8_t &branchOp) const
{
   const uint16_t body = (uint16_t)(branch - 1 - top);   // bytes before the count op
   uint8_t offset;
   if (body > 48 || !codeByte(branch, branchOp) || !isLoopBranch(branchOp) || !codeByte((uint16_t)(branch + 1), offset) ||
       (uint16_t)(branch + 2 + (int8_t)offset) != top || !codeByte((uint16_t)(branch - 1), count) || !isCount(count))
      return false;
   const uint8_t reg = (count == 0xCA || count == 0xE8) ? OpX : OpY;
   for (uint16_t at = 0; at != body;)
   {
      uint8_t op, last;
      if (!codeByte((uint16_t)(top + at), op)) return false;
      const uint8_t info = Ops.info[op];
      if ((info & (OpBad | reg)) || !codeByte((uint16_t)(top + at + (info & OpLen) - 1), last)) return false;
      at = (uint16_t)(at + (info & OpLen));
      if (at > body) return false;
   }
   return true;
}

// Steps the count of a counted loop, at its top, through up to 'most' iterations whose branch is
// taken; returns how many. N/Z follow the count, as the count op left them.
uint32_t SidMachine::countOn(uint8_t count, uint8_t branchOp, uint32_t most)
{
   const bool x = count == 0xCA || count == 0xE8;
   const uint8_t step = (count == 0xE8 || count == 0xC8) ? 1 : 0xFF;
   uint8_t v = x ? cpu_.X : cpu_.Y;
   uint32_t k = 0;
   for (; k < most && branchTaken(branchOp, (uint8_t)(v + step)); k++) v = (uint8_t)(v + step);
   if (k)
   {
      if (x) cpu_.X = v;
      else cpu_.Y = v;
      cpu_.P = (uint8_t)((cpu_.P & ~(M6502_NF | M6502_ZF)) | (v & M6502_NF) | (v ? 0 : M6502_ZF));
   }
   return k;
}

// At the fetch of a count op: if its next instruction is a BNE, BPL or BMI back to it, the cycles
// of the iterations that can be skipped (and skips them).
uint32_t SidMachine::delaySpan(uint16_t pc, uint8_t count, uint32_t limit)
{
   uint8_t branchOp, offset;
   if (!codeByte((uint16_t)(pc + 1), branchOp) || !isLoopBranch(branchOp) ||
       !codeByte((uint16_t)(pc + 2), offset) || offset != 0xFD || !linesQuiet())
      return 0;
   // Two cycles for the count op, three for the branch taken, a fourth when its target is on
   // another page than the instruction after it.
   const uint32_t period = ((uint16_t)(pc + 3) >> 8) != (pc >> 8) ? 6 : 5;
   const uint32_t skip = countOn(count, branchOp, baFree(eventSpan(limit)) / period) * period;
   if (skip) skipCycles(skip);
   return skip;
}

// At the fetch of a BNE, BPL or BMI: whether it closes a counted loop with a body.
FLASHMEM bool SidMachine::countedBranch(uint16_t pc) const
{
   uint8_t offset, count, branchOp;
   if (!codeByte((uint16_t)(pc + 1), offset) || offset >= 0xFD || offset < 0x80) return false;   // back, past the count op
   return countedLoop((uint16_t)(pc + 2 + (int8_t)offset), pc, count, branchOp);
}

// A CIA that only counts, advanced by cycles it was not ticked: its running timers count down.
static void countDown(m6526_t &c, uint32_t cycles)
{
   if (!cycles) return;
   bool running;
   if (timerSteady(c.ta, M6526_TA_INMODE_PHI2(c.ta.cr), running) && running) c.ta.counter = (uint16_t)(c.ta.counter - cycles);
   if (timerSteady(c.tb, M6526_TB_INMODE_PHI2(c.tb.cr), running) && running) c.tb.counter = (uint16_t)(c.tb.counter - cycles);
}

void SidMachine::skipCycles(uint32_t cycles)
{
   catchUp();
   countDown(cia1_, cycles);
   countDown(cia2_, cycles);
   for (CiaLazy &z : lazy_) z.at = cycle_ + cycles;
   cycle_ += cycles;
   skipped_ += cycles;
   if (spritesArmed() && (sprites_.dma || sprites_.fetch || spriteMatchIn() <= cycles))
   {
      // Sprite DMA moves from line to line: each VIC event in the skip runs, as it would ticked.
      for (uint32_t left = cycles;;)
      {
         const uint32_t to = (uint32_t)(vicNext_ - lineCycle_);
         if (to > left) { lineCycle_ = (uint16_t)(lineCycle_ + left); return; }
         left -= to;
         lineCycle_ = vicNext_;
         vicEvent();
      }
   }
   const uint32_t at = lineCycle_ + cycles, crossed = at / cyclesPerLine_;
   line_ = (uint16_t)((line_ + crossed) % linesPerFrame_);
   lineCycle_ = (uint16_t)(at % cyclesPerLine_);
   if (crossed)
   {
      // The last of lines $30 and $F8 the skip started decides the latch, as ticking would have.
      const uint32_t since30 = (line_ + linesPerFrame_ - 0x30) % linesPerFrame_, sinceF8 = (line_ + linesPerFrame_ - 0xF8) % linesPerFrame_;
      if (sinceF8 < crossed && sinceF8 < since30) denLatch_ = false;
      else if (since30 < crossed) denLatch_ = (vic_[0x11] & 0x10) != 0;
      ba_[0] = ba_[1] = ba_[2] = 0;   // no sprite fetches reach this line: none were on
      vicBadline();
   }
   vicNext_ = nextVicEvent();
}

// The lazy CIA tick. A CIA costs more to tick than the 6510, and in most cycles it only counts:
// its timers step down, and nothing loads, underflows, starts or stops, and no interrupt moves.
// ciaSpan proves that for the idle skip, IdleMargin short of the next underflow; the same proof
// lets tick() leave the CIA untouched while the CPU runs on, its line to the CPU held as it was.
// A cycle the CPU addresses it, or the end of that room, catches its timers up (counted down by
// the cycles it missed, as a skip does) and ticks it as before; so does anything that reads its
// counters (eventSpan, skipCycles, ciaWrite).
static constexpr uint32_t LazyRoom = 0x10000000;   // a CIA with no timer running: four minutes and more

SID_HOT void SidMachine::tickCia(m6526_t &c, CiaLazy &z, uint64_t cs, uint8_t pa)
{
   if ((int32_t)(cycle_ - todNext_) >= 0) todCatchUp();
   const uint32_t missed = cycle_ - z.at;
   countDown(c, missed);
   untouched_ += missed;
   uint64_t p = (pins_ & (0xFFFFFFULL | M6502_RW)) | cs;
   M6526_SET_PAB(p, pa, 0xFF);
   p = m6526_tick(&c, p);
   z.irq = (p & M6526_IRQ) != 0;
   z.at = cycle_ + 1;
   uint32_t room = LazyRoom;
   z.until = lazyCia && ciaSpan(c, room) ? z.at + room : z.at;
   if ((c.intr.imr1 & (1 << 2)) && (int32_t)(z.until - todNext_) > 0) z.until = todNext_;
}

void SidMachine::todCatchUp()
{
   while ((int32_t)(cycle_ - todNext_) >= 0)
   {
      m6526_tod_pulse(&cia1_);
      m6526_tod_pulse(&cia2_);
      const uint32_t q = todFrac_ + todPeriodQ16(ntsc_);
      todNext_ += q >> 16;
      todFrac_ = q & 0xFFFF;
   }
}

void SidMachine::catchUp()
{
   const uint32_t missed1 = cycle_ - lazy_[0].at, missed2 = cycle_ - lazy_[1].at;
   countDown(cia1_, missed1);
   countDown(cia2_, missed2);
   untouched_ += missed1 + missed2;
   lazy_[0].at = lazy_[1].at = cycle_;
}

SID_HOT void SidMachine::runFrame()
{
   if (presetDue_) presetVolumes();
   for (uint32_t n = cyclesPerFrame(); n;)
   {
      uint32_t skip = 0;
      // One test for the common cycle, neither a fetch nor held: this runs every cycle.
      if (!fastIdle || !(pins_ & (M6502_SYNC | M6502_RDY))) {}
      else if (pins_ & M6502_RDY)
      {
         if (pins_ & M6502_RW)
         {
            skip = stallSpan(n);
            if (skip) skipCycles(skip);
            held_ += skip ? skip : 1;
         }
      }
      else
      {
         const uint16_t pc = M6502_GET_ADDR(pins_);
         if (pc == idleAddr_ && idleIntact())
         {
            lastIdle_ = cycle_;
            looping_ = false;
            skip = idleSpan(n);
            if (skip) skipCycles(skip);
         }
         else
         {
            // The opcode is on the bus; codeByte says whether it came from code that can be read
            // again without touching I/O.
            const uint8_t op = M6502_GET_DATA(pins_);
            uint8_t again;
            if (isCount(op) && codeByte(pc, again) && (skip = delaySpan(pc, op, n)) != 0) loop_.dirty = true;
            else if (looping_) skip = loopSpan(pc, lastFetch_, n);
            else if (cycle_ - lastIdle_ > LoopAfter || (isLoopBranch(op) && codeByte(pc, again) && countedBranch(pc)))
            {
               looping_ = true;
               loop_ = LoopTrack{};
            }
         }
         lastFetch_ = pc;
      }
      if (skip) n -= skip;
      else { tick(); n--; }
   }
}
