// SPDX-License-Identifier: MIT
//
// The SID host extension: plays a .sid on a TeensyROM+ by emulating the C64 the
// tune runs in (SidMachine) and replaying its SID writes to the real chip by DMA,
// while the C64 itself runs only the small cartridge in stub/.
//
// It boots from the launch record the menu's Shift+S leaves, serves the
// cartridge, draws the tune's header on the C64 screen by DMA, times the emulator
// on this board, plays the tune's start song (SidBus.h puts every write on its
// cycle), scans the C64's keyboard itself, and hands the machine back to
// the menu.
//
//   node tools/build-host.mjs
//   (install the .TRH it writes with the core's tools/bench/hostinstall.py)
//
// Keys on the C64: X returns to the menu (so does the menu button, or resetting
// the C64). C captures the song as the real 6510 plays it (tools/README.md). F2
// shows the song's text from HVSC's STIL.txt.

#include <SD.h>
#include <EEPROM.h>
#include "Min_TeensyROM.h"
#include "Common/Common_Defs.h"
#include "Common/Menu_Regs.h"
#include "Common/DriveDirLoad.h"
#include "Common/C64Spans.h"
#include "Common/DMAControl.c"
#include "Common/IOHandlers.h"
#include "Common/MachineDetect.h"

uint8_t RAM_Image[RAM_ImageSize];
volatile uint8_t BtnPressed = false;
volatile uint8_t EmulateVicCycles = false;
uint8_t CurrentIOHandler = IOH_None;
StructMenuItem DriveDirMenu;
char DriveDirPath[MaxPathLength];
uint16_t LOROM_Mask, HIROM_Mask;
Stream *CmdChannel = &Serial;

#include "Common/ISRs.c"
#include "Common/VMHostABI.h"
#include "Common/VMFail.h"
#include "Common/VMRegistry.h"
#include "SidMachine.h"
#include "SidBus.h"
#include "SidLock.h"
#include "SidState.h"
#include "SidMute.h"
#include "SidSpeed.h"
#include "SidLength.h"
#include "SidSilence.h"
#include "SidSongEnd.h"
#include "SidStil.h"
#include "VisLights.h"
#include "VisRoll.h"
#include "VisScope.h"
#include "VisSpectrum.h"
#include "SidCapBus.h"
#include "SIDHostStub.bin.h"

extern "C" uint32_t set_arm_clock(uint32_t frequency);

// The host's own version, bumped by hand as the core's TRVersion is. The core it was built
// against shows on the Stats view.
#define SIDHostVersion "0.4.1"   //*VERSION*

__attribute__((used, section(".vmhostid")))
const VmHostId vmHostId = { VM_HOSTID_MAGIC, VM_ABI, 0, 0, "SIDHost", VM_HOST_CODE_FLOOR };

// The two hooks IOH_EasyFlash.c declares under FeatVMHost. This host never selects
// the EasyFlash handler, so they are never reached; they exist to link.
bool VMHostIO2(uint8_t, bool) { return false; }
void VMHostPoll() {}

// The cartridge's bytes in the cassette buffer (stub/source/SIDHostStub.asm).
enum : uint16_t { StubReadyAddr = 0x033F, StubGoAddr = 0x0341, StubVectorAddr = 0x0342 };
enum : uint8_t { StubReadyValue = 0xA5 };

// The detail VmFail::HostReturned carries back to the menu, which prints it. ExitStubSilent
// adds what the bus showed (StubSilentDetail), since this image has no other way to say it.
enum : uint32_t { ExitKey = 0, ExitButton = 1, ExitStubSilent = 2, ExitDmaFailed = 3 };

// RAM2 belongs to this image whole (it loads no modules), but the extension linker
// script refuses globals there, so the emulator's memory is addressed, not declared.
// Everything stays below VM_FAIL_BASE, where the record the menu reads lives.
enum : uint32_t {
   Ram2Base     = 0x20200000u,
   EmuRamAddr   = Ram2Base,                 // 64 KB
   EmuKernAddr  = EmuRamAddr + 0x10000,     // 8 KB
   EmuBasicAddr = EmuKernAddr + 0x2000,     // 8 KB
   EmuColorAddr = EmuBasicAddr + 0x2000,    // 1 KB
   FileAddr     = EmuColorAddr + 0x400,     // the .sid file: header, load address, 64 KB of data
   FileMax      = 0x7C + 2 + 0x10000,
   // The screen: the canvas's two planes, what was sent of each, and the stage the spans point
   // into; the scope's cells, what was sent of them, and their stage; the spectrum's samples,
   // its FFT's two halves and its cosine table. Below CaptureAddr, so a capture leaves it alone.
   CanvasAddr   = (FileAddr + FileMax + 31) & ~31u,
   SpansAddr    = CanvasAddr + 6 * SidCanvas::Cells,
   SpansMax     = 256,                      // per show(); a full redraw is 50, the rest wait a turn
   PlotAddr     = SpansAddr + SpansMax * sizeof(SidSpan),
   SpectrumAddr = (PlotAddr + 3 * SidPlot::Bytes + 31) & ~31u,
   SpectrumBytes = (3 * SidSpectrum::Size + SidSpectrum::Size / 2 + 1) * sizeof(float),
   // The songs' lengths and the tune's STIL entries, found once a launch: below CaptureAddr too.
   LengthsAddr  = (SpectrumAddr + SpectrumBytes + 31) & ~31u,
   StilAddr     = LengthsAddr + SidLengthFinder::MaxSongs * sizeof(uint32_t),
   WritesAddr   = StilAddr + SidStilBytes,
   WritesMax    = 4096,                     // one frame's writes, before they are cut into calls
   SlotCallsMax  = 1024,                    // per frame slot; the HVSC corpus peaks at 258 calls and 419 writes a frame
   SlotWritesMax = WritesMax,
   SlotCallsAddr  = WritesAddr + WritesMax * sizeof(SidWrite),
   SlotWritesAddr = SlotCallsAddr + 2 * SlotCallsMax * sizeof(SidCall),
   Ram2End      = SlotWritesAddr + 2 * SlotWritesMax * sizeof(BusWrite),
};
static_assert((uint32_t)Ram2End <= (uint32_t)VM_FAIL_BASE, "emulator buffers overlap the fail record");

// The databases are read through the writes' buffer, which nothing uses before a tune plays.
enum : uint32_t { LengthChunkAddr = WritesAddr, LengthChunk = 16384 };
static_assert(LengthChunk <= WritesMax * sizeof(SidWrite), "the database's chunks fit the writes' buffer");

// A capture's log takes everything above the .sid file: playback is stopped while it runs.
enum : uint32_t { CaptureAddr = WritesAddr, CaptureMax = ((uint32_t)VM_FAIL_BASE - CaptureAddr) / sizeof(SidCapRecord) };

enum : uint32_t {
   CaptureSeconds = 60,
   // A release from 0xFF at rate 0 is 6,804 cycles, after an ADSR delay of up to 32,768: 40.2 mS
   // on the slower PAL clock.
   SidResetmS = 45,
};

enum : uint32_t {
   StubWaitmS      = 500,    // after reset release: no DMA in a C128's first ~80 mS, and the KERNAL init runs
   StubTimeoutmS   = 5000,   // a stub that has not said ready by then never will
   PollmS          = 20,     // keyboard scans, about once a frame
   RepeatDelaymS   = 267,    // a held cursor key repeats as the KERNAL's: 16 jiffies, then every 4
   RepeatmS        = 67,
   BenchFrames     = 50,
   DmaFailLimit    = 10,     // consecutive polls with no read before giving up on the bus
   StartLeadmS     = 20,     // the first frame is due this long after both slots are full
   StatsmS         = 1000,
   ShowmS          = 10,     // how often the canvas's changes are handed on; a 50 Hz frame is 20
   DmaGuarduS      = 300,    // a transfer during playback waits for a gap this long before the next call
   DmaGuardWaitmS  = 20,     // but not longer: a tune that writes all the time leaves none
   DmaIdleWaitmS   = 100,    // a call already holding the bus is over long before this
   LockEdgeFrames  = 4,      // the phase lock asks where a real line begins every this many frames
   LockSlewCycles  = 65,     // and follows it by moving a frame up to a line either way; more starts it again
   LockWaitmS      = 5,      // the first edge, before the first frame is queued
   LockMissLimit   = 3,      // relocks in a row with no underrun or pause before them: the beams do not match
};

// The emulated machine's clock: the tune plays at its own rate on either machine.
enum : uint32_t { PalClockHz = 985248, NtscClockHz = 1022727 };

static SidMachine Machine;
static SidHeader Tune;
static bool TuneLoaded;
static char Status[41];           // why there is no tune, when there is none
static char TunePath[sizeof(VmLaunchRecord::content)];
static uint32_t *const SongLengths = (uint32_t *)LengthsAddr;   // in milliseconds, for songs 1-SongLengthCount
static uint16_t SongLengthCount;
static const char *LengthsNote;   // why songs get SidSongEnd's default length, for the screen
static char HvscPath[SidLengthFinder::PathMax];   // the tune's, as Songlengths.md5 names it; "" if not
static SidStilText Stil;          // the tune's STIL and BUGlist entries, in RAM2
static const char *StilWhy;      // why the tune has no STIL text, for the Info view
static uint16_t StilRows;         // the current song's rows in the Info view
static uint16_t StilPage;         // the page it shows

static SidFramePair Frames;
static bool Playing, Paused;
static uint8_t CurrentSong;       // 0-based
static uint32_t FramesReleased, Underruns, Overflows;
static uint64_t NextBaseQ16;      // ARM cycle at which the next queued frame's cycle 0 is due, 16.16
static uint32_t EmuFrames, EmuMaxArm;
static uint64_t EmuTotalArm;

// The phase lock (SidLock.h), on while the tune's standard is the machine's and its speed its own.
static SidLock Lock;
static bool LockStandard;         // the tune's standard is the machine's
static bool LockOn;               // the last frame queued was aligned, and the player runs on the machine's clock
static uint32_t LockFramePos;     // where the emulated beam is at each frame's cycle 0, in cycles into its frame
static uint32_t LockNominalQ16;   // the tune's clock, which the player goes back to without the lock
static uint8_t LockSince;         // frames queued since an edge was asked for
static uint32_t Relocks;          // frames moved further than LockSlewCycles: the first, and after an underrun or a pause
static bool LockJumped;           // the last frame's base moved for an underrun or a pause: a relock is expected
static uint8_t LockMisses;        // relocks in a row with no such reason

static SidCanvas Canvas;
static SidSpan *const Spans = (SidSpan *)SpansAddr;
static uint16_t ShownCount;       // spans handed to the player by the last show(), 0 if none
// Where each part of the last show's spans starts in Spans, and how many it has.
static struct { uint16_t canvasAt, canvasCount, plotAt, plotCount; int16_t charsetAt; } Shown;
// $D018: the screen at $0400 with the ROM's characters for the text views, or with the RAM
// copy the stub made for the scope's cells. 0 while what the VIC has is unknown.
enum : uint8_t { CharsetRom = 0x14, CharsetRam = 0x18 };
static uint8_t CharsetSent, CharsetWanted;
static uint32_t ResetReleasedmS, LastPollmS, LastStatsmS, LastShowmS;
static bool StubReady;
static char CaptureNote[41];      // what the last capture did, shown once the stub is back
static bool RomsRead, RomsReal;   // an RSID's KERNAL and BASIC: read from the machine, and fit to run on
static const char *RomsNote;      // why an RSID runs on the pseudo-KERNAL, for the screen
static uint8_t DmaFails;
static uint8_t LastKeys[SidKeys::Columns];   // the last scan
static uint8_t KeyCount;
static uint8_t RepeatCode;        // the cursor key held, 0 for none
static uint32_t RepeatAtmS;       // when it next repeats

// The views F1, F3, F5, F7 and F8 (Shift+F7) switch between, and Info on F2 (Shift+F1). Each draws rows
// ViewFirstRow-ViewLastRow, the pictures from SID 1 as the tune has played it; the rest of the screen is the
// same in all of them.
struct SidVisual
{
   const char *name;                                // on the bottom row
   void (*enter)(SidCanvas &);                      // what stays while the view shows
   void (*frame)(const SidState &, SidCanvas &);    // after each frame the player finishes
};
enum : uint8_t { LightsView, RollView, ScopeView, SpectrumView, StatsView, InfoView, ViewCount };   // F1, F3, F5, F7, F8, F2
enum : uint8_t { ViewFirstRow = 8, ViewLastRow = 18, ViewRows = ViewLastRow - ViewFirstRow + 1, ViewBarRow = 24,
                 MuteDigitsCol = 28, SpeedRow = 20, TimedRow = 22 };   // the help row's 123
// Row 22's F2 note, between the repeat mode (15 columns) and the timing (12 at most).
enum : uint8_t { InfoKeyCol = 16, InfoKeyWidth = 12 };
// Info leaves the view area's last row blank, so its text does not run into the song row.
enum : uint8_t { InfoRows = ViewRows - 1 };
static SidState Played;
static SidMute Mute;   // silences Played.muted's voices on the chip
static SidSpeed Speed;   // the playback speed, as the menu's SID player sets it; normal at each launch
static SidSilence Silence;   // whether the song sounds, from the frames as they play
static SidSongEnd SongEnd;   // and when it ends
static SidSongEnd::Mode Repeat = SidSongEnd::Off;   // the R key's; Off at each launch
// An end is taken in loop(), not in ServicePlayback, which also runs inside a transfer's wait.
static SidSongEnd::Action PendingEnd = SidSongEnd::Play;
static bool SongEnded;           // Off stopped after the last song; + and - start one again
static uint32_t ShownClockS;     // the clock's second on the screen
static SidSynth::Chip SidChip = SidSynth::Mos6581;   // the real chip, found once at launch
static bool SidChipFound;                            // the test ran: SidChip is its answer
static uint8_t View = LightsView;
static char BenchText[2][41], MachineText[41], KeyText[41];   // the Stats view's lines
// The time the visuals took after each frame played, per view: feeding the model, sampling,
// drawing.
static uint32_t VisFrames[ViewCount], VisMaxArm[ViewCount];
static uint64_t VisTotalArm[ViewCount];
static FLASHMEM void SetView(uint8_t view);
static FLASHMEM void DrawView();
static FLASHMEM void ShowMutes();
static FLASHMEM void ShowSpeed();
static FLASHMEM void ShowInfoKey();

// ------------------------------------------------------------- the way back

FLASHMEM void ReturnToMenu(uint32_t detail)
{
   SidPlayer::end();
   SetResetAssert;
   VmFail::set(VmFail::HostReturned, detail);
   EEPROM.write(VM_EEP_BOOTIND_ADDR, VM_BOOT_FROM_MIN);
   delay(10);   // let the EEPROM write complete before the reset
   RebootTR();
   while (true) ;
}

// ------------------------------------------------------------ C64 by DMA

static FLASHMEM void ServicePlayback();
static FLASHMEM SidMachineMem EmuMem();

// One transfer, then the bus back to the 6510: PerformDMA leaves /DMA asserted, and the C64
// stopped, until CloseDMA. While a tune plays, the transfer goes between its calls: a call due
// during it would start late, and one the player has already started holds the bus. The
// emulator keeps the player fed while the transfer waits for its gap.
static FLASHMEM bool C64Dma(DMA_Trans_RnW rnw, uint16_t addr, uint8_t *buf, uint32_t len, DMA_Addr_Mode mode)
{
   uint32_t began = millis();
   while (SidPlayer::busySoon(DmaGuarduS * (F_CPU_ACTUAL / 1000000)) && millis() - began < DmaGuardWaitmS)
      if (Playing) ServicePlayback();
   const bool heldOff = SidPlayer::HoldOff;   // a pause keeps the player held off after this
   SidPlayer::HoldOff = true;
   SidPlayer::wakeSnoop();   // the transfer runs in the PHI2 interrupt
   began = millis();
   while (SidPlayer::Holding || DMA_State != DMA_S_DisableReady)
      if (millis() - began >= DmaIdleWaitmS) { SidPlayer::HoldOff = heldOff; return false; }
   const bool ok = PerformDMA(rnw, addr, buf, len, mode) && CloseDMA();
   SidPlayer::HoldOff = heldOff;
   return ok;
}

// Bits 8-15: CIA1's control register A, 0 after a reset and running once the KERNAL's IOINIT
// has started the keyboard timer, so it tells a 6510 that never ran from a cartridge that
// crashed after it. Bits 16-23: the stub's ready byte. Bit 24: the reset line, 0 if
// something still holds it low.
static FLASHMEM uint32_t StubSilentDetail(uint8_t ready)
{
   uint8_t cra = 0xEE;   // stays this if the read fails
   C64Dma(DMA_READ, 0xDC0E, &cra, 1, DMA_ADDR_FIXED);
   const uint32_t reset = digitalReadFast(BiDir_Reset_PIN) ? 1 : 0;
   return ExitStubSilent | (uint32_t)cra << 8 | (uint32_t)ready << 16 | reset << 24;
}

// What changed on the screen, as spans: the canvas's, the scope's cells while it shows, and
// $D018 when the view needs the other character set. The switch to the ROM's goes first, so no
// text view's code shows a scope cell; the switch to the RAM's goes last, and only in a show the
// cells' diff was not cut short in (a diff that fills its room exactly waits a show too).
static FLASHMEM uint16_t GatherSpans()
{
   uint16_t n = 0;
   CharsetWanted = View == ScopeView ? CharsetRam : CharsetRom;
   const bool flip = CharsetWanted != CharsetSent;
   Shown.charsetAt = -1;
   if (flip && CharsetWanted == CharsetRom) { Shown.charsetAt = (int16_t)n; Spans[n++] = {0xD018, 1, &CharsetWanted}; }
   Shown.canvasAt = n;
   Shown.canvasCount = (uint16_t)Canvas.diff(Spans + n, SpansMax - n - 1);
   n += Shown.canvasCount;
   Shown.plotAt = n;
   const uint16_t room = SpansMax - n - 1;
   Shown.plotCount = View == ScopeView ? (uint16_t)VisScope::Plot.diff(Spans + n, room) : 0;
   n += Shown.plotCount;
   if (flip && CharsetWanted == CharsetRam && Shown.plotCount < room)
   {
      Shown.charsetAt = (int16_t)n;
      Spans[n++] = {0xD018, 1, &CharsetWanted};
   }
   return n;
}

// Records the first `done` spans GatherSpans made as on the C64.
static FLASHMEM void SpansSent(uint16_t done)
{
   const auto part = [done](uint16_t at, uint16_t count) { return done <= at ? 0 : (done - at < count ? done - at : count); };
   Canvas.sent(Spans + Shown.canvasAt, part(Shown.canvasAt, Shown.canvasCount));
   VisScope::Plot.sent(Spans + Shown.plotAt, part(Shown.plotAt, Shown.plotCount));
   if (Shown.charsetAt >= 0 && done > Shown.charsetAt) CharsetSent = CharsetWanted;
}

// What changed on the screen, to the C64. While a tune plays, the player writes it with the
// beam outside the text; the spans it finished are recorded once it is done with them, and a
// show it was stopped in is found again by the next diff. Otherwise the transfers are made here.
static FLASHMEM void ShowCanvas()
{
   if (Playing)
   {
      if (SidPlayer::DispPending) return;
      if (ShownCount && SidPlayer::DispIndex == ShownCount) SpansSent(ShownCount);
      ShownCount = GatherSpans();
      SidPlayer::show(Spans, ShownCount);
      return;
   }
   ShownCount = 0;
   const uint16_t n = GatherSpans();
   uint16_t done = 0;
   while (done < n && C64Dma(DMA_WRITE, Spans[done].addr, (uint8_t *)Spans[done].data, Spans[done].len, DMA_ADDR_INCREMENT)) done++;
   SpansSent(done);
}

// ------------------------------------------------------------- the tune

// One of HVSC's DOCUMENTS (Songlengths.md5, STIL.txt, BUGlist.txt) in the first folder up from the
// tune's that has one, so HVSC may sit anywhere on the card; else in /sidhost/. root, if given, gets
// the folder that holds DOCUMENTS ("" for the card's root), and stays "" for /sidhost/.
static FLASHMEM bool OpenDocument(const char *name, FsFile &f, char *root = nullptr, bool *inHvsc = nullptr)
{
   char path[sizeof TunePath + 32];
   if (root) root[0] = 0;
   if (inHvsc) *inHvsc = false;
   strcpy(path, TunePath);
   for (char *slash = strrchr(path, '/'); slash; slash = strrchr(path, '/'))
   {
      snprintf(slash + 1, sizeof path - (size_t)(slash + 1 - path), "DOCUMENTS/%s", name);
      f = SD.sdfs.open(path, O_RDONLY);
      *slash = 0;
      if (!f) continue;
      if (root) strcpy(root, path);
      if (inHvsc) *inHvsc = true;
      return true;
   }
   snprintf(path, sizeof path, "/sidhost/%s", name);
   f = SD.sdfs.open(path, O_RDONLY);
   return (bool)f;
}

static FLASHMEM void FindSongLengths(const uint8_t *file, uint32_t size)
{
   SongLengthCount = 0;
   HvscPath[0] = 0;
   LengthsNote = "No Songlengths.md5: 3:00 a song";
   FsFile f;
   if (!OpenDocument("Songlengths.md5", f)) return;
   uint8_t md5[16];
   SidMd5::of(file, size, md5);
   SidLengthFinder finder;
   finder.begin(md5, SongLengths, SidLengthFinder::MaxSongs);
   char *const chunk = (char *)LengthChunkAddr;
   bool done = false;
   for (int n; !done && (n = f.read(chunk, LengthChunk)) > 0;) done = finder.feed(chunk, (size_t)n);
   if (!done) finder.finish();
   f.close();
   SongLengthCount = finder.count();
   strcpy(HvscPath, finder.path());
   LengthsNote = finder.found() ? nullptr : "Not in Songlengths.md5: 3:00 a song";
}

// One file's search, through the writes' buffer, into Stil's buffer from `used`.
static FLASHMEM void SearchStil(FsFile &f, const char *path, uint16_t &used, bool grouped, SidStilEntry &tune, SidStilEntry *folder)
{
   SidStilFinder finder;
   finder.begin(path, (char *)StilAddr, used, SidStilBytes, grouped);
   char *const chunk = (char *)LengthChunkAddr;
   bool done = false;
   for (int n; !done && (n = f.read(chunk, LengthChunk)) > 0;) done = finder.feed(chunk, (size_t)n);
   f.close();
   tune = finder.tune();
   if (folder) *folder = finder.folder();
   used = finder.used();
}

// The tune's STIL entry and its folder's, from STIL.txt, and its entry in BUGlist.txt, for the Info
// view. Found by the path Songlengths.md5 gave, so after FindSongLengths.
static FLASHMEM void FindStil()
{
   Stil = SidStilText{(const char *)StilAddr, {}, {}, {}};
   char root[sizeof TunePath];
   bool inHvsc;
   FsFile f;
   if (!OpenDocument("STIL.txt", f, root, &inHvsc)) { StilWhy = "No STIL.txt"; return; }
   SidStilSource source;
   const char *path = sidStilPath(HvscPath, TunePath, inHvsc ? root : nullptr, source);
   if (!path) { f.close(); StilWhy = "No HVSC path for this tune"; return; }
   uint16_t used = 0;
   SearchStil(f, path, used, true, Stil.tune, &Stil.folder);
   if (OpenDocument("BUGlist.txt", f)) SearchStil(f, path, used, false, Stil.bug, nullptr);
   StilWhy = Stil.tune.found || Stil.folder.found || Stil.bug.found ? nullptr : "Not in STIL.txt";
}

static FLASHMEM void LoadTune()
{
   VmLaunchRecord launch{};
   unsigned attempt = 1;
   while (!SD.sdfs.begin(SdioConfig(FIFO_SDIO)))
   {
      if (++attempt > 3) { strcpy(Status, "SD card did not start"); return; }
      delay(50);
   }
   if (!VmRegistry::consume(launch)) { strcpy(Status, "No launch record"); return; }
   strcpy(TunePath, launch.content);
   FsFile f = SD.sdfs.open(launch.content, O_RDONLY);
   if (!f || f.isDirectory()) { f.close(); strcpy(Status, "File not found"); return; }
   const uint32_t size = f.fileSize();
   uint8_t *file = (uint8_t *)FileAddr;
   const bool read = size <= FileMax && f.read(file, size) == (int)size;
   f.close();
   if (!read) { strcpy(Status, "File too large or unreadable"); return; }
   if (!sidParse(file, size, Tune)) { strcpy(Status, "Header rejected"); return; }
   FindSongLengths(file, size);
   FindStil();
   TuneLoaded = true;
   CurrentSong = (uint8_t)(Tune.startSong - 1);
}

// The tune's first BenchFrames frames from a fresh start, in microseconds: the average, the
// worst, and the init call. False if the driver found no free page.
static FLASHMEM bool TimeFrames(const SidMachineMem &mem, uint32_t &avg, uint32_t &worst, uint32_t &init)
{
   Machine.init(mem, Tune.clock == 2);
   if (!Machine.load(Tune)) return false;
   Machine.recordMarker = false;   // as at launch, whatever playback left it at
   Machine.setWriteBuffer((SidWrite *)WritesAddr, WritesMax);
   const uint32_t perUs = F_CPU_ACTUAL / 1000000;
   const uint32_t start = ARM_DWT_CYCCNT;
   Machine.start((uint8_t)(Tune.startSong - 1));
   init = (ARM_DWT_CYCCNT - start) / perUs;
   uint32_t total = 0;
   worst = 0;
   for (uint32_t frame = 0; frame < BenchFrames; frame++)
   {
      Machine.clearWrites();
      const uint32_t t = ARM_DWT_CYCCNT;
      Machine.runFrame();
      const uint32_t spent = ARM_DWT_CYCCNT - t;
      total += spent;
      if (spent > worst) worst = spent;
   }
   avg = total / BenchFrames / perUs;
   worst /= perUs;
   return true;
}

// How long one frame of the tune takes to emulate on this board: with the PHI2 interrupt running
// as it will while the tune plays, and with it detached, which splits the interrupt's share from
// the emulator's own cost. The stub runs from RAM by now, so the C64 does not need the cartridge
// served while the interrupt is off.
static FLASHMEM void BenchEmulator(char *line, size_t cap, char *line2, size_t cap2)
{
   const SidMachineMem mem = EmuMem();
   uint32_t avg, worst, init;
   if (!TimeFrames(mem, avg, worst, init)) { snprintf(line, cap, "No free page for the driver"); line2[0] = 0; return; }
   snprintf(line, cap, "Emu uS/frame avg %lu max %lu init %lu", (unsigned long)avg, (unsigned long)worst, (unsigned long)init);
   detachInterrupt(digitalPinToInterrupt(PHI2_PIN));
   TimeFrames(mem, avg, worst, init);
   attachInterrupt(digitalPinToInterrupt(PHI2_PIN), isrPHI2, RISING);
   NVIC_SET_PRIORITY(IRQ_GPIO6789, 16);
   snprintf(line2, cap2, "No PHI2 int: avg %lu max %lu init %lu", (unsigned long)avg, (unsigned long)worst, (unsigned long)init);
}

// ------------------------------------------------------------- playback

static FLASHMEM SidMachineMem EmuMem()
{
   SidMachineMem mem{(uint8_t *)EmuRamAddr, (uint8_t *)EmuKernAddr, (uint8_t *)EmuBasicAddr, (uint8_t *)EmuColorAddr};
   mem.realRoms = RomsReal;
   return mem;
}

// An RSID runs on the machine's own KERNAL and BASIC, read once a launch while the stub holds $01
// at $37. One tune a launch, so they go where a PSID's pseudo-KERNAL is built. A KERNAL the driver
// cannot call into leaves the tune on the pseudo-KERNAL, which has no BASIC: a BASIC tune stays
// silent.
static FLASHMEM void ReadRoms()
{
   RomsRead = true;
   bool read = false;
   for (uint8_t tries = 2; tries && !read; tries--)
      read = C64Dma(DMA_READ, 0xA000, (uint8_t *)EmuBasicAddr, 0x2000, DMA_ADDR_INCREMENT) &&
             C64Dma(DMA_READ, 0xE000, (uint8_t *)EmuKernAddr, 0x2000, DMA_ADDR_INCREMENT);
   RomsReal = read && SidMachine::romsUsable((const uint8_t *)EmuKernAddr, (const uint8_t *)EmuBasicAddr);
   if (!read) RomsNote = Tune.basic ? "ROMs not read: BASIC tune silent" : "ROMs not read: pseudo-KERNAL";
   else if (!RomsReal) RomsNote = Tune.basic ? "KERNAL not recognized: BASIC tune silent" : "KERNAL not recognized: pseudo-KERNAL";
}

static FLASHMEM SidFrame EmptySlot(uint8_t n)
{
   return SidFrame{(SidCall *)SlotCallsAddr + n * SlotCallsMax, (BusWrite *)SlotWritesAddr + n * SlotWritesMax,
                   SlotCallsMax, SlotWritesMax, 0, 0, 0, 0, false, 0};
}

// A frame's length at the playback speed, in ARM cycles, 16.16.
static FLASHMEM uint64_t FramePeriodQ16()
{
   return ((uint64_t)Machine.cyclesPerFrame() * SidPlayer::ArmPerCycleQ16 * Speed.inverse) >> 16;
}

// The phase lock, as each frame is queued: the frame's base moves to where the real beam is at the
// emulated beam's place, and the player runs on the machine's clock as the lock measures it.
static FLASHMEM void LockFrame()
{
   const bool jumped = LockJumped;
   LockJumped = false;
   Lock.expire((uint32_t)(NextBaseQ16 >> 16));
   // The standard is read again: a C64 Ultimate can switch it from its menu while a tune plays.
   if (!LockStandard || Speed.rate != SidSpeed::Unit || Machine.ntsc() != ((TimingVidTODClks & rvtcNTSC) != 0))
   {
      if (LockOn) SidPlayer::setRate(LockNominalQ16);
      LockOn = false;
      SidPlayer::EdgeNew = false;   // an edge from before would be taken as new once the lock is back
      return;
   }
   if (SidPlayer::EdgeNew)
   {
      Lock.edge(SidPlayer::EdgeArm, SidPlayer::EdgeLow, SidPlayer::EdgeSampleLine, SidPlayer::EdgeSampleArm);
      SidPlayer::EdgeNew = false;
   }
   const bool near = Lock.near((uint32_t)(NextBaseQ16 >> 16));
   if (near)
   {
      const uint32_t rate = Lock.armPerCycleQ16();
      if (!LockOn || rate != SidPlayer::ArmPerCycleQ16) SidPlayer::setRate(rate);
      const uint64_t aligned = Lock.align(NextBaseQ16, LockFramePos, LockSlewCycles);
      if ((int64_t)(aligned - NextBaseQ16) <= (int64_t)LockSlewCycles * rate) LockMisses = 0;
      else
      {
         Relocks++;
         // Frames that keep moving later play the tune slowly: a frame of another length than the
         // emulated one, such as an old NTSC VIC-II's 64-cycle lines. The lock stops for this song.
         if (!jumped && LockOn && ++LockMisses >= LockMissLimit)
         {
            LockStandard = false;
            SidPlayer::setRate(LockNominalQ16);
            LockOn = false;
            return;
         }
      }
      NextBaseQ16 = aligned;
      LockOn = true;
   }
   if (LockSince < LockEdgeFrames) LockSince++;
   if ((LockSince >= LockEdgeFrames || !near) && !SidPlayer::EdgeWanted)
   {
      LockSince = 0;
      SidPlayer::findEdge();
   }
}

// Hands a frame to the player with the time it is due. A frame the player cannot start in time
// means the emulator fell behind: the clock starts again from the time the player gives it, a
// tempo glitch instead of a burst of calls played back to back.
static FLASHMEM void QueueFrame(const SidFrame *f)
{
   LockFrame();
   uint32_t base = (uint32_t)(NextBaseQ16 >> 16);
   const uint32_t asked = base;
   SidPlayer::queue(f, base);
   if (base != asked)
   {
      Underruns++;
      LockJumped = true;
      NextBaseQ16 = (uint64_t)base << 16;
   }
   NextBaseQ16 += FramePeriodQ16();
}

static FLASHMEM const SidFrame *EmulateFrame()
{
   const uint32_t t = ARM_DWT_CYCCNT;
   SidFrame *f = Frames.produce(Machine);
   const uint32_t spent = ARM_DWT_CYCCNT - t;
   Mute.apply(*f, Played, Machine.cyclesPerFrame());   // before the calls are retimed: it works in the frame's own cycles
   Speed.retime(*f);
   EmuFrames++;
   EmuTotalArm += spent;
   if (spent > EmuMaxArm) EmuMaxArm = spent;
   if (f->overflow) Overflows++;
   return f;
}

// The song, its clock and length (a default length in grey), and below, the repeat mode.
static FLASHMEM void ShowSong()
{
   char line[41], clock[12], length[12];
   const uint32_t ms = SongEnd.clockMs();
   ShownClockS = ms / 1000;
   sidLengthText(ms, clock);
   sidLengthText(SongEnd.lengthMs(), length);
   const int at = snprintf(line, sizeof line, "Song %u of %u  %s / ", CurrentSong + 1, Tune.songs, clock);
   snprintf(line + at, sizeof line - at, "%s%s", length, Paused ? "  paused" : SongEnded ? "  ended" : "");
   const bool stopped = Paused || SongEnded;
   Canvas.line(19, line, stopped ? 10 : 1);
   if (!stopped && !SongEnd.timed() && at < SidCanvas::Cols) Canvas.text((uint8_t)at, 19, length, 12);
   static const char *const RepeatText[] = {"Repeat off  (R)", "Repeat song (R)", "Repeat all  (R)"};
   const char *timed = sidSpeedIsCia(Tune, CurrentSong) ? "CIA timed" : "raster timed";
   Canvas.line(TimedRow, RepeatText[Repeat], 15);
   Canvas.text((uint8_t)(SidCanvas::Cols - strlen(timed)), TimedRow, timed, 15);
   ShowInfoKey();
}

static FLASHMEM bool StartPlayback(uint8_t song0)
{
   CurrentSong = song0;
   Paused = false;
   StilRows = sidStilRows(Stil, (uint16_t)(song0 + 1), 0, 0, nullptr);
   StilPage = 0;
   if (View == InfoView) SetView(InfoView);
   Machine.init(EmuMem(), Tune.clock == 2);
   SongEnd.start(song0 < SongLengthCount ? SongLengths[song0] : 0, Machine.cyclesPerFrame(), Machine.ntsc() ? NtscClockHz : PalClockHz);
   PendingEnd = SidSongEnd::Play;
   SongEnded = false;
   if (!Machine.load(Tune)) return false;
   Machine.recordMarker = true;   // where each play call returns: the speed retimes by them
   Machine.start(song0);
   Silence.reset(Machine.cycle(), sidExtraAddr(Tune.sid2Addr), sidExtraAddr(Tune.sid3Addr), &VisScope::Model);
   Frames.init(EmptySlot(0), EmptySlot(1), (SidWrite *)WritesAddr, WritesMax);
   Frames.marker = SidMachine::DRIVER_MARKER;   // and they stay off the bus
   FramesReleased = Underruns = Overflows = 0;
   EmuFrames = EmuTotalArm = EmuMaxArm = 0;
   memset(VisFrames, 0, sizeof VisFrames);
   memset(VisMaxArm, 0, sizeof VisMaxArm);
   memset(VisTotalArm, 0, sizeof VisTotalArm);
   SidPlayer::begin(Machine.ntsc() ? NtscClockHz : PalClockHz, sidExtraAddr(Tune.sid2Addr), sidExtraAddr(Tune.sid3Addr),
                    TimingVidTODClks & rvtcNTSC);
   LockNominalQ16 = SidPlayer::ArmPerCycleQ16;
   LockStandard = Machine.ntsc() == ((TimingVidTODClks & rvtcNTSC) != 0);
   LockOn = false;
   LockSince = LockMisses = 0;
   Relocks = 0;
   LockJumped = false;
   Lock.reset(F_CPU_ACTUAL, Machine.ntsc() ? NtscClockHz : PalClockHz, Machine.cyclesPerLine(), Machine.linesPerFrame());
   LockFramePos = Machine.rasterCycle();
   if (LockStandard) SidPlayer::findEdge();
   Played.reset(sidExtraAddr(Tune.sid2Addr), sidExtraAddr(Tune.sid3Addr));
   Mute.reset(Played);   // after Played's chips: the first frames are muted with them
   VisScope::Model.reset(Machine.cycle());
   VisSpectrum::Spectrum.reset(Machine.cycle(), (TimingVidTODClks & rvtcNTSC) ? NtscClockHz : PalClockHz);
   SidPlayer::scanKeys();
   const SidFrame *first = EmulateFrame(), *second = EmulateFrame();
   NextBaseQ16 = (uint64_t)(ARM_DWT_CYCCNT + StartLeadmS * (F_CPU_ACTUAL / 1000)) << 16;
   // A hold of its own finds the first edge a line or two after it is asked for. With it in, the
   // tune starts on the real beam; without, the first relock moves a frame that follows one playing.
   for (const uint32_t began = millis(); LockStandard && SidPlayer::EdgeWanted && millis() - began < LockWaitmS;) {}
   QueueFrame(first);
   QueueFrame(second);
   Playing = true;
   return true;
}

// The player out and the chip silent, as a reset leaves it, before another song starts.
static FLASHMEM void StopPlayback()
{
   if (!Playing) return;
   SidPlayer::end();
   Playing = Paused = false;
   uint8_t regs[25]{};
   C64Dma(DMA_WRITE, 0xD400, regs, sizeof regs, DMA_ADDR_INCREMENT);
}

static FLASHMEM void ChangeSong(int step)
{
   if (!TuneLoaded || (Tune.songs < 2 && !SongEnded)) return;
   StopPlayback();
   if (!StartPlayback((uint8_t)((CurrentSong + Tune.songs + step) % Tune.songs))) Canvas.line(21, "No free page for the driver", 10);
   ShowSong();
}

// A song's end, as SidSongEnd decided it after a frame played: the next song, this one again, or
// after the last, nothing more.
static FLASHMEM void EndSong()
{
   const SidSongEnd::Action action = PendingEnd;
   PendingEnd = SidSongEnd::Play;
   if (!Playing) return;
   StopPlayback();
   if (action == SidSongEnd::Stop) SongEnded = true;
   else if (!StartPlayback(action == SidSongEnd::Restart ? CurrentSong : (uint8_t)((CurrentSong + 1) % Tune.songs)))
      Canvas.line(21, "No free page for the driver", 10);
   ShowSong();
}

// R: off, the song again and again, or every song from the first after the last.
static FLASHMEM void ChangeRepeat()
{
   Repeat = (SidSongEnd::Mode)((Repeat + 1) % 3);
   if (TuneLoaded) ShowSong();
}

// Each chip the tune writes gets its last volume register back, or with mute that register's
// filter mode bits and a volume of 0.
static FLASHMEM void SetVolumes(bool mute)
{
   for (uint8_t chip = 0; chip < 3; chip++)
   {
      if (!SidPlayer::ChipBase[chip]) continue;
      uint8_t volume = SidPlayer::LastVolume[chip] & (mute ? 0xF0 : 0xFF);
      C64Dma(DMA_WRITE, SidPlayer::ChipBase[chip] + 0x18, &volume, 1, DMA_ADDR_FIXED);
   }
}

// A pause stops the calls and turns the volume down, as a player on the C64 would; the queued
// frames wait, and resume moves them to now so the tune carries on where it stopped. The
// screen still goes out.
static FLASHMEM void TogglePause()
{
   if (!Playing) return;
   if (!Paused)
   {
      SidPlayer::pause(DmaIdleWaitmS);
      Paused = true;
      SetVolumes(true);
   }
   else
   {
      SetVolumes(false);
      const uint32_t lead = StartLeadmS * (F_CPU_ACTUAL / 1000);
      const uint32_t moved = SidPlayer::resume(lead);
      if (SidPlayer::HaveNext) NextBaseQ16 += (uint64_t)moved << 16;
      else NextBaseQ16 = (uint64_t)(ARM_DWT_CYCCNT + lead) << 16;
      LockJumped = true;
      Lock.forget();
      SidPlayer::EdgeNew = false;   // found during the pause, perhaps long enough ago to read as new
      Paused = false;
   }
   ShowSong();
}

// Frees the slots the player is done with and fills them, each once sidFrameDue lets it: the
// emulator stays a frame ahead of the player, and through a silence no more than two frame
// periods ahead of the clock.
// The frames the player is done with feed the visuals: SID 1's registers, the model, and while
// the spectrum shows, its samples up to each write.
static FLASHMEM void ServicePlayback()
{
   SidPlayer::checkWake();
   if (Paused) return;
   bool played = false;
   const uint32_t began = ARM_DWT_CYCCNT;
   const bool sampled = View == SpectrumView;
   SidSynth &model = VisScope::Model;
   model.noiseHeld = View == ScopeView || sampled ? 0 : 7;
   for (const uint32_t done = SidPlayer::FramesDone; FramesReleased != done; FramesReleased++)
   {
      const SidFrame &f = *Frames.front();
      Played.newFrame();
      for (uint16_t c = 0; c < f.callCount; c++)
      {
         const SidCall &call = f.calls[c];
         for (uint16_t i = call.first; i < call.first + call.count && i < f.writeCount - f.hostWrites; i++)
         {
            const BusWrite &w = f.writes[i];
            const uint32_t at = f.startCycle + call.frameAt + w.offset;
            Played.write(w.addr, w.played);
            Silence.before(at);
            const int8_t reg = Played.sid1Reg(w.addr);
            if (reg < 0)
            {
               Silence.write(w.addr, w.played, at);
               continue;
            }
            if (sampled) VisSpectrum::Spectrum.sampleTo(model, at);
            model.write((uint8_t)reg, w.played, at);
            VisSpectrum::Spectrum.write((uint8_t)reg, w.played);
            Silence.writeSid1((uint8_t)reg, w.played, at);
         }
      }
      const uint32_t end = f.startCycle + Machine.cyclesPerFrame();
      const uint8_t heard = Silence.endFrame(end);
      if (sampled) VisSpectrum::Spectrum.sampleTo(model, end);
      model.run(end);
      const SidSongEnd::Action action = SongEnd.frame(heard, Repeat, CurrentSong + 1 == Tune.songs);
      if (PendingEnd == SidSongEnd::Play) PendingEnd = action;
      Frames.release();
      played = true;
   }
   if (played)
   {
      if (SongEnd.clockMs() / 1000 != ShownClockS) ShowSong();
      const uint8_t view = View;
      DrawView();
      const uint32_t spent = ARM_DWT_CYCCNT - began;
      VisFrames[view]++;
      VisTotalArm[view] += spent;
      if (spent > VisMaxArm[view]) VisMaxArm[view] = spent;
   }
   if (Frames.ready() < 2 && sidFrameDue((uint32_t)(NextBaseQ16 >> 16), ARM_DWT_CYCCNT, (uint32_t)(FramePeriodQ16() >> 16)))
      QueueFrame(EmulateFrame());
}

// Appends `label` and a count in at most five characters, exact up to 99,999 and then in thousands
// or millions, so that a row of counts stays within the 40 columns however long a tune plays.
static FLASHMEM int AddCount(char *line, size_t cap, int n, const char *label, uint32_t count, bool negative = false)
{
   if (n < 0 || (size_t)n >= cap) return n;
   const uint32_t most = negative ? 9999 : 99999;   // the sign takes one of the five
   const char *unit = "";
   if (count > most)
   {
      count /= 1000;
      unit = "k";
      if (count > most / 10) { count /= 1000; unit = "M"; }
   }
   return n + snprintf(line + n, cap - n, "%s%s%lu%s", label, negative ? "-" : "", (unsigned long)count, unit);
}

static FLASHMEM void ShowPlayStats()
{
   if (View != StatsView) return;
   char line[48];
   const size_t cap = sizeof line;
   const uint32_t perCycle = SidPlayer::ArmPerCycleQ16 >> 16, perUs = F_CPU_ACTUAL / 1000000;
   const int32_t slack = SidPlayer::MinSlackArm;
   const int32_t lead = slack == INT32_MAX ? 0 : slack / (int32_t)perCycle;
   int n = AddCount(line, cap, 0, "Frames ", SidPlayer::FramesDone);
   n = AddCount(line, cap, n, " calls ", SidPlayer::Calls);
   AddCount(line, cap, n, " chained ", SidPlayer::Chained);
   Canvas.line(14, line, 7);
   // In uS, as the bench line on row 8 says: the unit has no room here.
   n = AddCount(line, cap, 0, "Emu avg ", EmuFrames ? (uint32_t)(EmuTotalArm / EmuFrames) / perUs : 0);
   n = AddCount(line, cap, n, " max ", EmuMaxArm / perUs);
   AddCount(line, cap, n, " underruns ", Underruns);
   Canvas.line(15, line, 7);
   n = AddCount(line, cap, 0, "Writes ", SidPlayer::Writes);
   n = AddCount(line, cap, n, " BA ", SidPlayer::BaWaits);
   if (LockOn)
   {
      n = AddCount(line, cap, n, " lock ", Relocks);
      AddCount(line, cap, n, "/", Lock.edges);
   }
   else snprintf(line + n, cap - n, " no lock");
   Canvas.line(16, line, 7);
   n = AddCount(line, cap, 0, "Late ", SidPlayer::LateCalls);
   n = AddCount(line, cap, n, "/", SidPlayer::LateWrites);
   n = AddCount(line, cap, n, " lead ", (uint32_t)(lead < 0 ? -lead : lead), lead < 0);
   AddCount(line, cap, n, " ovf ", Overflows);
   Canvas.line(17, line, Overflows || SidPlayer::LateWrites ? 10 : 7);
   n = AddCount(line, cap, 0, "Screen ", SidPlayer::DispBytes);
   n = AddCount(line, cap, n, " holds ", SidPlayer::DispHolds);
   if (SidPlayer::MissedWakes) AddCount(line, cap, n, " missed ", SidPlayer::MissedWakes);
   else if (!SidPlayer::QuietOn) snprintf(line + n, cap - n, " quiet off");
   else snprintf(line + n, cap - n, " quiet %lu%%", (unsigned long)SidPlayer::quietPercent());
   Canvas.line(18, line, SidPlayer::MissedWakes ? 10 : 7);
   // Each picture view's visuals, on rows 11 and 13 between the bench's lines and the key's.
   for (uint8_t worst = 0; worst < 2; worst++)
   {
      int n = snprintf(line, sizeof line, "uS %s F1-F7", worst ? "max" : "avg");
      for (uint8_t v = 0; v < StatsView && n < (int)sizeof line; v++)
      {
         const uint32_t us = worst ? VisMaxArm[v] / perUs : VisFrames[v] ? (uint32_t)(VisTotalArm[v] / VisFrames[v]) / perUs : 0;
         n += snprintf(line + n, sizeof line - n, "%6lu", (unsigned long)us);
      }
      Canvas.line(worst ? 13 : 11, line, 7);
   }
}

// ------------------------------------------------------------- capture

// The file beside the tune: <name>.s<song>.<pal|ntsc>.cap, or .on.cap with the screen on, so
// the two captures of one song do not replace each other. A failed write leaves no file.
static FLASHMEM bool SaveCapture(const SidCapHeader &head, char *path, size_t cap)
{
   const char *slash = strrchr(TunePath, '/'), *dot = strrchr(TunePath, '.');
   const int stem = (int)(dot && (!slash || dot > slash) ? dot - TunePath : strlen(TunePath));
   snprintf(path, cap, "%.*s.s%u.%s%s.cap", stem, TunePath, head.song + 1u, (head.flags & SidCapNtsc) ? "ntsc" : "pal",
            (head.flags & SidCapScreenOn) ? ".on" : "");
   FsFile f = SD.sdfs.open(path, O_WRONLY | O_CREAT | O_TRUNC);
   if (!f) return false;
   const uint32_t bytes = head.count * sizeof(SidCapRecord);
   const bool ok = f.write(&head, sizeof head) == sizeof head && f.write((const uint8_t *)CaptureAddr, bytes) == bytes;
   const bool closed = f.close();
   if (ok && closed) return true;
   SD.sdfs.remove(path);
   return false;
}

// The real SID, 6581 or 8580, told the way tunes tell it: voice 3 on saw and triangle at the top
// frequency, where a period is 256 cycles, and OSC3 read on 256 cycles in a row. A 6581's
// combined waveforms read next to nothing and never set bit 7; an 8580's set it for about a
// quarter of each period. Voice 3 is off the output and the volume 0 meanwhile, so nothing
// sounds whatever its envelope holds; its registers, the filter's and the volume end at 0. The
// models then answer combined waveforms as the chip does: the tune's OSC3 reads, the scope, the
// spectrum.
static FLASHMEM void DetectSidChip()
{
   uint8_t quiet = 0x80, test = SidSynth::Test, top[2] = {0xFF, 0xFF}, sawTri = 0x30, zeros[0x0B] = {}, osc3[256] = {};
   for (uint8_t tries = 0; tries < 3 && !SidChipFound; tries++)
   {
      SidChipFound = C64Dma(DMA_WRITE, 0xD418, &quiet, 1, DMA_ADDR_FIXED) && C64Dma(DMA_WRITE, 0xD412, &test, 1, DMA_ADDR_FIXED) &&
                     C64Dma(DMA_WRITE, 0xD40E, top, 2, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, 0xD412, &sawTri, 1, DMA_ADDR_FIXED) &&
                     C64Dma(DMA_READ, 0xD41B, osc3, sizeof osc3, DMA_ADDR_FIXED);
      C64Dma(DMA_WRITE, 0xD40E, zeros, sizeof zeros, DMA_ADDR_INCREMENT);
   }
   bool high = false;
   for (uint16_t i = 0; i < sizeof osc3 && SidChipFound; i++) high |= osc3[i] & 0x80;
   SidChip = high ? SidSynth::Mos8580 : SidSynth::Mos6581;
   Machine.sidChip = SidChip;
   VisScope::Model.chip = SidChip;
}

// A real SID's oscillators have run since power-on and its envelopes are where the last tune
// left them; the emulated one starts each voice at phase 0, its noise register reset and its
// envelope at 0. The test bits give the first two. Every register to 0 then holds them there
// (frequency 0) and releases at rate 0. Only the rate counters' phase stays unknown: up to a
// step's worth of an envelope's timing.
static FLASHMEM bool ResetRealSid()
{
   uint8_t test = SidSynth::Test, zeros[0x15] = {};
   const bool ok = C64Dma(DMA_WRITE, 0xD404, &test, 1, DMA_ADDR_FIXED) && C64Dma(DMA_WRITE, 0xD40B, &test, 1, DMA_ADDR_FIXED) &&
                   C64Dma(DMA_WRITE, 0xD412, &test, 1, DMA_ADDR_FIXED) &&
                   C64Dma(DMA_WRITE, 0xD400, zeros, sizeof zeros, DMA_ADDR_INCREMENT);
   delay(SidResetmS);
   return ok;
}

// The current song played by the real 6510, with every SID write logged from the bus
// (SidCapBus.h): the comparison with the emulator is the harness's --compare. The C64
// gets the RAM image startNative builds, the same driver the emulator runs, while the
// stub keeps running; the vectors are the prologue's to set. The stub's loop jumps through
// its vector once its flag is set, and the flag is the last write, a transfer of its own, so
// the loop never finds the flag without the vector. Then the screen goes off (unless
// screenOn), the capture runs, and a reset brings the stub back.
static FLASHMEM void Capture(bool screenOn)
{
   if (!TuneLoaded) return;
   const uint8_t song = CurrentSong;
   if (Tune.loadAddr < 0x0400 || (Tune.loadAddr <= 0xDFFF && Tune.loadEnd >= 0xD000))
   {
      Canvas.line(21, "Capture: tune loads below $0400 or in I/O", 10);
      return;
   }
   StopPlayback();
   const bool ntsc = TimingVidTODClks & rvtcNTSC;
   Machine.init(EmuMem(), ntsc);
   if (!Machine.load(Tune)) { Canvas.line(21, "Capture: no free page for the driver", 10); StartPlayback(song); return; }
   const uint16_t prologue = Machine.startNative(song, !screenOn);
   uint8_t *ram = (uint8_t *)EmuRamAddr;
   const uint16_t page = (uint16_t)(Machine.driverPage() << 8);
   uint8_t vector[2] = {(uint8_t)prologue, (uint8_t)(prologue >> 8)}, go = 1, charset = CharsetRom;

   SetExROMDeassert;   // a tune at $8000-$9FFF reads its own bytes; the stub runs from RAM
   // The ROM's characters first: a tune may load over the RAM copy at $2000 the scope shows.
   // On the real ROMs the emulated machine booted, and the stub's start-up left the real one
   // differently (no BASIC set-up, the top of memory below the cartridge): pages 0 and 2 and the
   // vectors in page 3 go over as the emulated boot left them. The stub's loop is above them.
   // A BASIC tune also needs what BASIC's set-up left around it: the marks above BASIC's stack,
   // and the zero before the program, where RUN starts reading.
   const bool booted = !Machine.realRoms() ||
                       (C64Dma(DMA_WRITE, 0x0002, ram + 0x0002, 0xFE, DMA_ADDR_INCREMENT) &&
                        C64Dma(DMA_WRITE, 0x0200, ram + 0x0200, 0x100, DMA_ADDR_INCREMENT) &&
                        C64Dma(DMA_WRITE, 0x0300, ram + 0x0300, StubReadyAddr - 0x0300, DMA_ADDR_INCREMENT) &&
                        (!Tune.basic || C64Dma(DMA_WRITE, 0x01FC, ram + 0x01FC, 2, DMA_ADDR_INCREMENT)));
   const uint16_t from = Tune.basic ? (uint16_t)(Tune.loadAddr - 1) : Tune.loadAddr;
   const bool sent = C64Dma(DMA_WRITE, 0xD018, &charset, 1, DMA_ADDR_FIXED) && ResetRealSid() && booted &&
                     C64Dma(DMA_WRITE, page, ram + page, 256, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, from, ram + from, Tune.loadEnd - from + 1u, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, 0xFFFA, ram + 0xFFFA, 6, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, 0x02A6, ram + 0x02A6, 1, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, StubVectorAddr, vector, sizeof vector, DMA_ADDR_INCREMENT) &&
                     C64Dma(DMA_WRITE, StubGoAddr, &go, 1, DMA_ADDR_FIXED);
   if (sent)
   {
      SidCapBus::begin((SidCapRecord *)CaptureAddr, CaptureMax, sidExtraAddr(Tune.sid2Addr), sidExtraAddr(Tune.sid3Addr));
      const uint32_t limit = CaptureSeconds * (ntsc ? NtscClockHz : PalClockHz);
      while (SidCapBus::Count < CaptureMax && SidCapBus::Cycle < limit)
         if (BtnPressed) { SidCapBus::end(); ReturnToMenu(ExitButton); }
      SidCapBus::end();

      SidCapHeader head{};
      memcpy(head.magic, SidCapMagic, sizeof head.magic);
      head.version = SidCapVersion;
      head.flags = (uint8_t)((ntsc ? SidCapNtsc : 0) | (screenOn ? SidCapScreenOn : 0));
      head.song = song;
      head.count = SidCapBus::Count;
      head.cycles = SidCapBus::Cycle;
      char path[sizeof TunePath + 24];
      if (SaveCapture(head, path, sizeof path))
      {
         const char *name = strrchr(path, '/');
         snprintf(CaptureNote, sizeof CaptureNote, "%lu writes: %s", (unsigned long)head.count, name ? name + 1 : path);
      }
      else snprintf(CaptureNote, sizeof CaptureNote, "Capture not saved: SD write failed");
   }
   else snprintf(CaptureNote, sizeof CaptureNote, "Capture failed: DMA did not complete");

   // The stub back as a cold start leaves it: the cartridge, a reset, the screen redrawn.
   SetExROMAssert;
   StubReady = false;
   CurrentSong = song;
   doReset = true;
}

static FLASHMEM void DrawScreen()
{
   char line[48];
   Canvas.clear(1);
   Canvas.line(0, "TeensyROM SIDHost", 7);
   Canvas.text(SidCanvas::Cols - (sizeof("v" SIDHostVersion) - 1), 0, "v" SIDHostVersion, 12);
   const char *name = strrchr(TunePath, '/');
   Canvas.line(2, name ? name + 1 : "(no file)", 15);   // the first 40 characters
   if (TuneLoaded)
   {
      Canvas.line(3, Tune.name, 1);
      Canvas.line(4, Tune.author, 1);
      Canvas.line(5, Tune.released, 1);
      snprintf(line, sizeof line, "%s v%u $%04X-$%04X %s, start song %u",
               Tune.rsid ? "RSID" : "PSID", Tune.version, Tune.loadAddr, Tune.loadEnd,
               Tune.clock == 2 ? "NTSC" : "PAL", Tune.startSong);
      Canvas.line(6, line, 12);
      ShowCanvas();   // the bench takes up to a couple of seconds: the tune's header shows meanwhile
      BenchEmulator(BenchText[0], sizeof BenchText[0], BenchText[1], sizeof BenchText[1]);
   }
   else Canvas.line(3, Status, 10);
   snprintf(MachineText, sizeof MachineText, "Machine: %s %s %s  core " TRVersion TRVersionSuffix,
            (TimingVidTODClks & rvtcC128) ? "C128" : "C64", (TimingVidTODClks & rvtcNTSC) ? "NTSC" : "PAL",
            !SidChipFound ? "SID?" : SidChip == SidSynth::Mos8580 ? "8580" : "6581");
   Canvas.line(23, "+/- song  Space pause  Mute 123  X menu", 15);
   ShowMutes();
   ShowSpeed();
   SetView(View);
}

// A keyboard scan by DMA, as the player makes it in its holds, for when nothing plays.
static FLASHMEM bool ScanKeysDma(uint8_t scan[SidKeys::Columns])
{
   uint8_t columns = 0x00, rows = 0xFF;
   if (!C64Dma(DMA_WRITE, 0xDC00, &columns, 1, DMA_ADDR_FIXED) || !C64Dma(DMA_READ, 0xDC01, &rows, 1, DMA_ADDR_FIXED)) return false;
   memset(scan, 0xFF, SidKeys::Columns);
   if (rows == 0xFF) return true;
   for (uint8_t c = 0; c < SidKeys::Columns; c++)
   {
      columns = (uint8_t)~(1u << c);
      if (!C64Dma(DMA_WRITE, 0xDC00, &columns, 1, DMA_ADDR_FIXED) || !C64Dma(DMA_READ, 0xDC01, &scan[c], 1, DMA_ADDR_FIXED)) return false;
   }
   return true;
}

// The help row's "Mute 123", as the menu's SID player shows it: a muted voice's digit is an x.
static FLASHMEM void ShowMutes()
{
   for (uint8_t v = 0; v < 3; v++)
   {
      const bool muted = Played.muted & (1 << v);
      Canvas.put((uint8_t)(MuteDigitsCol + v), 23, SidCanvas::screenCode(muted ? 'x' : (char)('1' + v)), muted ? 11 : 15);
   }
}

// The speed line, as the menu's SID player prints its speed and its control type, with the keys.
static FLASHMEM void ShowSpeed()
{
   char line[41], speed[16];
   Speed.text(speed, sizeof speed);
   snprintf(line, sizeof line, "Speed %s  (CRSR, L, D)", speed);
   Canvas.line(SpeedRow, line, Speed.rate == SidSpeed::Unit ? 15 : 1);
}

// A speed key, from the next frame emulated. A speed the menu's player would refuse changes nothing.
static FLASHMEM void ChangeSpeed(SidSpeed::Change c)
{
   if (TuneLoaded && Speed.change(c, Machine.cyclesPerFrame())) ShowSpeed();
}

// Voice v of SID 1 silent on the chip, or back, from the next frame emulated; the views mark it
// at once.
static FLASHMEM void ToggleMute(uint8_t v)
{
   Played.muted ^= (uint8_t)(1 << v);
   ShowMutes();
   DrawView();
}

static FLASHMEM void ShowKey(SidKeys::Key key)
{
   snprintf(KeyText, sizeof KeyText, "Key $%02X  modifiers $%02X  count %u", key.code, key.mods, ++KeyCount);
   if (View == StatsView) Canvas.line(12, KeyText, 1);
}

// ------------------------------------------------------------- views

// The bench, the machine, the last key and the player's counters, for the developer.
static FLASHMEM void StatsEnter(SidCanvas &c)
{
   c.line(8, BenchText[0], 13);
   c.line(9, BenchText[1], 13);
   c.line(10, MachineText, 12);
   c.line(12, KeyText, 1);
   if (Playing) ShowPlayStats();
}

static FLASHMEM void StatsFrame(const SidState &, SidCanvas &) {}   // the counters go once a second

// The song's text from STIL.txt and BUGlist.txt, a page of rows at a time.
static FLASHMEM void InfoEnter(SidCanvas &c)
{
   if (!TuneLoaded) return;
   static const uint8_t KindColor[] = {14, 15, 15, 10, 12};   // song, file, folder, bug, note
   SidStilRow rows[InfoRows];
   const uint16_t song = (uint16_t)(CurrentSong + 1);
   StilRows = sidStilRows(Stil, song, (uint16_t)(StilPage * InfoRows), InfoRows, rows);
   if (StilPage && StilPage * InfoRows >= StilRows)
   {
      StilPage = 0;
      StilRows = sidStilRows(Stil, song, 0, InfoRows, rows);
   }
   if (!StilRows)
   {
      char line[41];
      if (StilWhy) snprintf(line, sizeof line, "%s", StilWhy);
      else snprintf(line, sizeof line, "Nothing in STIL.txt for song %u", song);
      c.line(ViewFirstRow, line, 12);
      return;
   }
   const uint16_t shown = StilRows - StilPage * InfoRows < InfoRows ? StilRows - StilPage * InfoRows : InfoRows;
   for (uint16_t i = 0; i < shown; i++) c.line((uint8_t)(ViewFirstRow + i), rows[i].text, KindColor[rows[i].kind]);
}

static FLASHMEM void InfoFrame(const SidState &, SidCanvas &) {}   // drawn on entry, a page turn and a song change

// Row 22's note that F2 has something to show, with the page while Info shows.
static FLASHMEM void ShowInfoKey()
{
   char text[InfoKeyWidth + 1] = "";
   const uint16_t pages = (uint16_t)((StilRows + InfoRows - 1) / InfoRows);
   if (StilRows && View == InfoView && pages > 1)
   {
      if (pages < 10) snprintf(text, sizeof text, "F2 info %u/%u", StilPage + 1, pages);
      else snprintf(text, sizeof text, "F2 %u/%u", StilPage + 1, pages);
   }
   else if (StilRows) strcpy(text, "F2 info");
   Canvas.text(InfoKeyCol, TimedRow, text, 15, InfoKeyWidth);
}

// F2: the Info view, and in it the next page, the first after the last.
static FLASHMEM void InfoKey()
{
   StilPage = View == InfoView && (StilPage + 1) * InfoRows < StilRows ? StilPage + 1 : 0;
   SetView(InfoView);
}

static const SidVisual Views[ViewCount] = {
   {"Lights", VisLights::enter, VisLights::frame},
   {"Roll", VisRoll::enter, VisRoll::frame},
   {"Scope", VisScope::enter, VisScope::frame},
   {"Spectrum", VisSpectrum::enter, VisSpectrum::frame},
   {"Stats", StatsEnter, StatsFrame},
   {"Info", InfoEnter, InfoFrame},
};

static FLASHMEM void DrawView() { Views[View].frame(Played, Canvas); }

static FLASHMEM void SetView(uint8_t view)
{
   View = view;
   for (uint8_t row = ViewFirstRow; row <= ViewLastRow; row++) Canvas.line(row, "", 1);
   Views[view].enter(Canvas);
   Views[view].frame(Played, Canvas);
   // The picture views, on F1-F7; Stats, for the developer, is on F8 and not listed.
   Canvas.line(ViewBarRow, "", 1);
   uint8_t col = 0;
   for (uint8_t v = 0; v < StatsView; v++)
   {
      char name[16];
      snprintf(name, sizeof name, "F%u %s", 1 + 2 * v, Views[v].name);
      col += Canvas.text(col, ViewBarRow, name, v == view ? 1 : 11) + 1;
   }
   if (TuneLoaded) ShowInfoKey();
}

// --------------------------------------------------------------- setup

FLASHMEM void setup()
{
   set_arm_clock(816000000);   // as the stock host: slight overclock, no cooling required
   SetLEDOn;

   for (uint8_t PinNum = 0; PinNum < sizeof(OutputPins); PinNum++) pinMode(OutputPins[PinNum], OUTPUT);
   SetAddrPortDirIn;
   SetAddrBufsIn;
   SetDataPortDirIn;
   SetDataBufIn;
   SetDMADeassert;
   SetIRQDeassert;
   SetNMIDeassert;
   pinMode(BiDir_Reset_PIN, INPUT_PULLUP);
   attachInterrupt(digitalPinToInterrupt(BiDir_Reset_PIN), isrButton, FALLING);   // a C64 reset ends the host
   SetResetAssert;
   pinMode(Special_Btn_In_PIN, INPUT_PULLUP);
   for (uint8_t PinNum = 0; PinNum < sizeof(InputPins); PinNum++) pinMode(InputPins[PinNum], INPUT);
   pinMode(Menu_Btn_In_PIN, INPUT_PULLUP);
   pinMode(PHI2_PIN, INPUT_PULLUP);
   attachInterrupt(digitalPinToInterrupt(Menu_Btn_In_PIN), isrButton, FALLING);
   attachInterrupt(digitalPinToInterrupt(PHI2_PIN), isrPHI2, RISING);
   NVIC_SET_PRIORITY(IRQ_GPIO6789, 16);

   // Entered on purpose, or not at all (the core's docs/Architecture/Extension-Hosts.md, "The marker").
   if (ReadButton == 0) runMainTRApp();
   uint32_t magic = 0;
   EEPROM.get(VM_EEP_MAGIC_ADDR, magic);
   // The layout half only: a core release that changes just the settings half must not stop the
   // host. Every field read or written here is a layout field, so no settings check is needed.
   if (!vm_eep_layout_ok(magic)) runMainTRApp();
   char marker[5]{};
   EEPreadNBuf(VM_EEP_BOOTNAME_ADDR, (uint8_t *)marker, 4);
   if (strcmp(marker, VM_HOST_MARKER) != 0) runMainTRApp();

   // PAL/NTSC from PHI2, C64/C128 from the main image's pair, as the stock host.
   if (TimeVideoStdAtBoot() != 0xff) SetVideoStdDMATiming(MeasuredVidStd);
   uint8_t machine[2];
   EEPreadNBuf(VM_EEP_MACHINE_ADDR, machine, 2);
   const int Machine64 = vm_launch_machine(machine);
   if (Machine64 >= 0)
      SetVideoStdDMATiming(MeasuredVidStd == 0xff ? Machine64 : (uint8_t)((Machine64 & ~rvtcNTSC) | MeasuredVidStd));

   Canvas.init(SidCanvasMem{(uint8_t *)CanvasAddr, (uint8_t *)CanvasAddr + SidCanvas::Cells, (uint8_t *)CanvasAddr + 2 * SidCanvas::Cells,
                             (uint8_t *)CanvasAddr + 3 * SidCanvas::Cells, (uint8_t *)CanvasAddr + 4 * SidCanvas::Cells}, 1);
   Played.reset(0, 0);   // nothing written yet, for a view drawn before any tune plays
   VisScope::Model.reset(0);
   VisScope::init(SidPlotMem{(uint8_t *)PlotAddr, (uint8_t *)PlotAddr + SidPlot::Bytes, (uint8_t *)PlotAddr + 2 * SidPlot::Bytes});
   float *const spectrum = (float *)SpectrumAddr;
   VisSpectrum::Spectrum.init(SidSpectrumMem{spectrum, spectrum + SidSpectrum::Size, spectrum + 2 * SidSpectrum::Size,
                                             spectrum + 3 * SidSpectrum::Size});
   VisRoll::setClock((TimingVidTODClks & rvtcNTSC) ? NtscClockHz : PalClockHz);
   VisScope::setClock((TimingVidTODClks & rvtcNTSC) ? NtscClockHz : PalClockHz);
   LoadTune();

   // The cartridge: 8 KB at ROML, served from RAM because the PHI2 ISR may not read flash.
   memset(RAM_Image, 0xFF, 8192);
   memcpy(RAM_Image, SIDHostStub_bin, sizeof SIDHostStub_bin);
   LOROM_Image = RAM_Image;
   HIROM_Image = NULL;
   LOROM_Mask = HIROM_Mask = 0x1fff;
   CurrentIOHandler = IOH_None;
   EmulateVicCycles = false;
   SetGameDeassert;
   SetExROMAssert;
   doReset = true;
   BtnPressed = !ReadButton;
}

// ---------------------------------------------------------------- loop

// A key as GETIN would have returned it.
static FLASHMEM void HandleKey(uint8_t code)
{
   switch (code)
   {
      case 'X': ReturnToMenu(ExitKey); break;
      case '+': ChangeSong(1); break;
      case '-': ChangeSong(-1); break;
      case ' ': case 'P': case 0x8A: TogglePause(); break;   // P and F4 as the menu's SID player has them
      case 'C': Capture(false); break;
      case 0xC3: Capture(true); break;   // Shift+C: the screen stays on, badlines and all
      case 0x85: case 0x86: case 0x87: case 0x88:   // F1, F3, F5, F7
         SetView((uint8_t)(code - 0x85));
         break;
      case 0x8C: SetView(StatsView); break;   // F8
      case 0x89: InfoKey(); break;   // F2
      // Speed, on the menu's SID player's keys.
      case 0x1D: ChangeSpeed(SidSpeed::IncMinor); break;   // CRSR right
      case 0x9D: ChangeSpeed(SidSpeed::DecMinor); break;   // CRSR left
      case 0x91: ChangeSpeed(SidSpeed::IncMajor); break;   // CRSR up
      case 0x11: ChangeSpeed(SidSpeed::DecMajor); break;   // CRSR down
      case 'L': ChangeSpeed(SidSpeed::ToggleLog); break;
      case 'D': ChangeSpeed(SidSpeed::Default); break;
      case 'R': ChangeRepeat(); break;
      case '1': case '2': case '3': ToggleMute((uint8_t)(code - '1')); break;
   }
}

// Thread mode, like setup(): from flash, and so is whatever the compiler folds into it.
FLASHMEM void loop()
{
   FollowVideoStd();
   if (BtnPressed) ReturnToMenu(ExitButton);

   if (doReset)
   {
      SetResetAssert;
      delay(50);
      SetResetInput;
      delay(50);   // debounce
      doReset = false;
      BtnPressed = false;
      Phi2ResetReleased();
      ResetReleasedmS = millis();
      return;
   }

   if (Playing) ServicePlayback();
   if (PendingEnd != SidSongEnd::Play) EndSong();
   const uint32_t now = millis();
   if (Playing && now - LastStatsmS >= StatsmS) { LastStatsmS = now; ShowPlayStats(); }
   if (StubReady && now - LastShowmS >= ShowmS) { LastShowmS = now; ShowCanvas(); }
   if (now - ResetReleasedmS < StubWaitmS || now - LastPollmS < (StubReady ? PollmS : 100)) return;
   LastPollmS = now;

   if (!StubReady)
   {
      uint8_t ready = 0;
      if (!C64Dma(DMA_READ, StubReadyAddr, &ready, 1, DMA_ADDR_FIXED))
      {
         if (++DmaFails >= DmaFailLimit) ReturnToMenu(ExitDmaFailed);
         return;
      }
      DmaFails = 0;
      if (ready != StubReadyValue)
      {
         if (now - ResetReleasedmS > StubTimeoutmS) ReturnToMenu(StubSilentDetail(ready));
         return;
      }
      StubReady = true;
      memset(LastKeys, 0xFF, sizeof LastKeys);
      Canvas.invalidate();   // the KERNAL cleared the screen after the reset
      VisScope::Plot.invalidate();   // the stub copied the ROM's characters over the cells
      CharsetSent = 0;
      if (!SidChipFound) DetectSidChip();   // the stub runs nothing that touches the SID
      if (TuneLoaded && Tune.rsid && !RomsRead) ReadRoms();   // before DrawScreen's bench starts the tune
      DrawScreen();
      if (CaptureNote[0]) Canvas.line(21, CaptureNote, 13);
      if (TuneLoaded)
      {
         if (StartPlayback(CurrentSong)) ShowSong();   // the start song, or the one a capture played
         else Canvas.line(21, "No free page for the driver", 10);
         if (RomsReal && Tune.rsid && !Machine.realRoms())
         {
            RomsReal = false;   // the boot timed out, and the pseudo-KERNAL is built over the ROMs now
            RomsNote = Tune.basic ? "KERNAL did not boot: BASIC tune silent" : "KERNAL did not boot: pseudo-KERNAL";
         }
      }
      if (!CaptureNote[0] && RomsNote) Canvas.line(21, RomsNote, 10);
      else if (!CaptureNote[0] && Playing && LengthsNote) Canvas.line(21, LengthsNote, 15);
      return;
   }

   // While a tune plays, the player scans the keys in its own holds: the scan asked for at the
   // last poll (or at the start) is taken here and the next one asked for.
   uint8_t scan[SidKeys::Columns];
   const bool read = Playing ? !SidPlayer::KeysWanted : ScanKeysDma(scan);
   if (!read)
   {
      if (++DmaFails >= DmaFailLimit) ReturnToMenu(ExitDmaFailed);
      return;
   }
   DmaFails = 0;
   if (Playing)
   {
      for (uint8_t c = 0; c < SidKeys::Columns; c++) scan[c] = SidPlayer::KeyMatrix[c];
      SidPlayer::scanKeys();
   }
   SidKeys::Key keys[4];
   const size_t n = SidKeys::pressed(LastKeys, scan, keys, 4);
   memcpy(LastKeys, scan, sizeof LastKeys);
   for (size_t i = 0; i < n && StubReady; i++)   // a capture ends with the stub restarting
   {
      ShowKey(keys[i]);
      HandleKey(keys[i].code);
      const uint8_t c = keys[i].code;
      if (c == 0x1D || c == 0x9D || c == 0x11 || c == 0x91) { RepeatCode = c; RepeatAtmS = now + RepeatDelaymS; }
   }
   // The cursor keys repeat while held, as GETIN's do for the menu's player; the speed is what
   // they set. Only they: SPACE, which the KERNAL repeats too, pauses here.
   if (RepeatCode && (!StubReady || !SidKeys::held(scan, RepeatCode))) RepeatCode = 0;
   else if (RepeatCode && (int32_t)(now - RepeatAtmS) >= 0)
   {
      RepeatAtmS = now + RepeatmS;   // from now: a late poll gives one repeat, not a burst
      HandleKey(RepeatCode);
   }
}

// The shared minimal sources call these; same bodies as MinimalBoot.ino.
void EEPwriteNBuf(uint16_t addr, const uint8_t* buf, uint8_t len)
{
   while (len--) EEPROM.write(addr+len, buf[len]);
}

void EEPwriteStr(uint16_t addr, const char* buf)
{
   EEPwriteNBuf(addr, (uint8_t*)buf, strlen(buf)+1); //include terminator
}

void EEPreadNBuf(uint16_t addr, uint8_t* buf, uint16_t len)
{
   while (len--) buf[len] = EEPROM.read(addr+len);
}

void EEPreadStr(uint16_t addr, char* buf)
{
   uint16_t CharNum = 0;

   do
   {
      buf[CharNum] = EEPROM.read(addr+CharNum);
   } while (buf[CharNum++] !=0); //end on termination, but include it in buffer
}
