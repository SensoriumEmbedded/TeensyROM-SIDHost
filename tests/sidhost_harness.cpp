// SPDX-License-Identifier: MIT
// Native driver for the SID host's emulated machine (host/):
// loads a .sid, plays it, and prints the SID register image once per row so the
// output can be checked against siddump's, or every register write with its
// cycle. Build: c++ -std=gnu++17 -O2 -I host tests/sidhost_harness.cpp
// host/SidMachine.cpp host/SidSynth.cpp host/SidLength.cpp host/SidSilence.cpp host/SidSongEnd.cpp
// host/SidStil.cpp host/SidCanvas.cpp
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "SidMachine.h"
#include "SidCalls.h"
#include "SidCapture.h"
#include "SidLength.h"
#include "SidSilence.h"
#include "SidSongEnd.h"
#include "SidStil.h"

static void usage()
{
   fprintf(stderr,
      "usage: sidhost_harness <file.sid> [options]\n"
      "  -a <n>        song to play, 0-based (default: the file's start song)\n"
      "  -n <rows>     rows to print (default 3000)\n"
      "  -t <seconds>  rows as seconds at 50 per second\n"
      "  --rows calls|frames  a row per play call (default when the driver calls play) or per video frame\n"
      "  --pal | --ntsc       override the file's clock\n"
      "  --trace       print every SID write as 'cycle addr value' instead of rows\n"
      "  --max-frames <n>     give up after this many frames without the rows arriving (default 4x rows)\n"
      "  --flat-io     VIC and CIA registers read back what was written, like a timing-free reference\n"
      "  --fixed-reads OSC3 and ENV3 read 3 and 0, as siddump answers, instead of the SID model's values\n"
      "  --chip 8580   the SID model answers combined waveforms as an 8580 (default 6581), for a capture from one\n"
      "  --io-reads    print every read of $D000-$DFFF and $00/$01 as 'cycle pc addr value', per frame\n"
      "  --zero-regs   enter play with A=X=Y=0, as siddump does (experiment)\n"
      "  --no-fast-idle  tick every cycle of the driver's idle loop (the reference for the fast-forward)\n"
      "  --no-lazy-cia   tick both CIAs every cycle (the reference for the lazy tick)\n"
      "  --no-badlines   the VIC's badlines never hold the CPU, as in siddump\n"
      "  --no-sprite-dma the VIC's sprite fetches never hold the CPU, as in siddump\n"
      "  --no-volume-preset  each chip starts at volume 0, as a reset and siddump leave it, not 15; always so\n"
      "                with --native, --write-cap and --compare, as in a capture\n"
      "  --calls       print each frame's bus calls, as the host replays them, and a summary\n"
      "  --call-stats  the summary only\n"
      "  --max-gap <n> cycles between two writes of one call, at most (default: the host's)\n"
      "  --max-span <n>  cycles from a call's first write to its last, at most (default: the host's)\n"
      "  --slot-calls <n> | --slot-writes <n>  a frame slot's capacity (default 1024 calls, 32768 writes)\n"
      "  --native      start as a real C64 does in SIDHost's capture mode: chips from reset, the prologue sets them\n"
      "  --blank       with --native or --write-cap: the prologue turns the screen off, as a capture does\n"
      "  --write-cap <file>  write the writes of -n frames, play markers included, as a capture file\n"
      "  --compare <file>    compare a capture file with this emulation, play call by play call, or write by\n"
      "                write for a tune with no play markers\n"
      "  --roms <dir>  an RSID runs on these ROMs: <dir>/kernal and <dir>/basic, or VICE's file names there;\n"
      "                a C64 BASIC tune runs only on them\n"
      "  --songlengths <file>  print the tune's MD5 and its songs' lengths from an HVSC Songlengths.md5, read as\n"
      "                the host reads it, then stop (with --silence, go on)\n"
      "  --stil <file> print each song's rows from an HVSC STIL.txt as the Info view pages them, found by the path\n"
      "                --songlengths gave, else the tune's path below the folder holding DOCUMENTS, else from its\n"
      "                MUSICIANS, DEMOS or GAMES folder; then stop (with --silence, go on)\n"
      "  --buglist <file>  with --stil, the tune's entry from an HVSC BUGlist.txt too\n"
      "  --silence     play -n frames and print where the song is heard and audible, and its silences of a second\n"
      "                or more, by frame, as the host judges them; and where the host would end it, at the length\n"
      "                --songlengths found or the default\n"
      "  --length <ms> the song's length for --silence, in place of --songlengths\n");
}

// The tune's lengths from the database, which is read in the host's chunks, and song's in lengthMs;
// the HVSC path the database names for it in hvscPath.
static bool printLengths(const char *path, const std::vector<uint8_t> &file, const SidHeader &h, uint16_t song, uint32_t &lengthMs,
                         std::string &hvscPath)
{
   FILE *db = fopen(path, "rb");
   if (!db) { fprintf(stderr, "cannot open %s\n", path); return false; }
   uint8_t md5[16];
   SidMd5::of(file.data(), file.size(), md5);
   printf("# md5 ");
   for (uint8_t b : md5) printf("%02x", b);
   printf("\n");
   uint32_t ms[SidLengthFinder::MaxSongs];
   SidLengthFinder finder;
   finder.begin(md5, ms, SidLengthFinder::MaxSongs);
   char chunk[4096];
   bool done = false;
   for (size_t n; !done && (n = fread(chunk, 1, sizeof chunk, db)) > 0;) done = finder.feed(chunk, n);
   if (!done) finder.finish();
   fclose(db);
   lengthMs = song < finder.count() ? ms[song] : 0;
   hvscPath = finder.path();
   if (!finder.found()) { printf("# not in the database\n"); return true; }
   printf("# path %s\n", finder.path());
   for (uint16_t s = 0; s < h.songs; s++)
      if (s < finder.count()) printf("# song %u: %lu ms\n", s + 1u, (unsigned long)ms[s]);
      else printf("# song %u: no length\n", s + 1u);
   return true;
}

static std::string slashes(const char *p)
{
   std::string s = p;
   for (char &c : s) if (c == '\\') c = '/';
   return s;
}

// One file's search in the host's chunks, into the shared buffer from `used`.
static bool searchStil(const char *file, const char *hvscPath, char *buf, uint16_t &used, bool grouped, SidStilEntry &tune,
                       SidStilEntry *folder)
{
   FILE *f = fopen(file, "rb");
   if (!f) { fprintf(stderr, "cannot open %s\n", file); return false; }
   SidStilFinder finder;
   finder.begin(hvscPath, buf, used, SidStilBytes, grouped);
   static char chunk[16384];
   bool done = false;
   for (size_t n; !done && (n = fread(chunk, 1, sizeof chunk, f)) > 0;) done = finder.feed(chunk, n);
   fclose(f);
   tune = finder.tune();
   if (folder) *folder = finder.folder();
   used = finder.used();
   return true;
}

// Every song's rows from STIL.txt (and BUGlist.txt), as the host finds and pages them.
static bool printStil(const char *stilFile, const char *bugFile, const char *tunePath, const std::string &lengthsPath, const SidHeader &h)
{
   const std::string tune = slashes(tunePath), stil = slashes(stilFile);
   // The folder holding DOCUMENTS, when the file is in one, as the host's walk up finds it.
   std::string root;
   bool haveRoot = false;
   const size_t slash = stil.rfind('/');
   if (slash != std::string::npos)
   {
      const std::string dir = stil.substr(0, slash);
      const size_t up = dir.rfind('/');
      std::string name = dir.substr(up == std::string::npos ? 0 : up + 1);
      for (char &c : name) c = (char)toupper((unsigned char)c);
      if (name == "DOCUMENTS") { root = up == std::string::npos ? "" : dir.substr(0, up); haveRoot = true; }
   }
   SidStilSource source;
   const char *hvscPath = sidStilPath(lengthsPath.c_str(), tune.c_str(), haveRoot ? root.c_str() : nullptr, source);
   if (!hvscPath) { printf("# stil: no HVSC path\n"); return true; }
   static const char *const From[] = {"", "Songlengths.md5", "below the HVSC root", "its folders"};
   printf("# stil path %s (from %s)\n", hvscPath, From[source]);
   static char buf[SidStilBytes];
   SidStilText t{buf, {}, {}, {}};
   uint16_t used = 0;
   if (!searchStil(stilFile, hvscPath, buf, used, true, t.tune, &t.folder)) return false;
   if (bugFile && !searchStil(bugFile, hvscPath, buf, used, false, t.bug, nullptr)) return false;
   const auto entry = [](const char *name, const SidStilEntry &e) {
      if (e.found) printf("# stil %s: %u bytes%s\n", name, e.len, e.cut ? " (cut)" : "");
      else printf("# stil %s: none\n", name);
   };
   entry("tune", t.tune);
   entry("folder", t.folder);
   if (bugFile) entry("bug", t.bug);
   for (uint16_t s = 1; s <= h.songs; s++)
   {
      const uint16_t n = sidStilRows(t, s, 0, 0, nullptr);
      std::vector<SidStilRow> rows(n);
      sidStilRows(t, s, 0, n, rows.data());
      printf("# song %u: %u rows\n", s, n);
      for (const SidStilRow &r : rows) printf("%u|%s\n", r.kind, r.text);
   }
   return true;
}

// Where a song sounds, frame by frame: the first and last frame, and each silence of minLen frames
// or more as start:frames, an "e" on one still open at the end.
struct Spans
{
   long first = -1, last = -1, quietFrom = -1;
   std::string list;
   void frame(long i, bool sound, long minLen)
   {
      if (sound)
      {
         if (first < 0) first = i;
         if (quietFrom >= 0 && i - quietFrom >= minLen) list += std::to_string(quietFrom) + ":" + std::to_string(i - quietFrom) + ",";
         quietFrom = -1;
         last = i;
      }
      else if (first >= 0 && quietFrom < 0) quietFrom = i;
   }
   void end(long n, long minLen)
   {
      if (quietFrom >= 0 && n - quietFrom >= minLen) list += std::to_string(quietFrom) + ":" + std::to_string(n - quietFrom) + "e,";
   }
};

// The first of the names that opens, read whole into an 8 KB ROM.
static bool readRom(const std::string &dir, std::initializer_list<const char *> names, std::vector<uint8_t> &rom)
{
   for (const char *name : names)
   {
      FILE *f = fopen((dir + "/" + name).c_str(), "rb");
      if (!f) continue;
      const bool ok = fread(rom.data(), 1, rom.size(), f) == rom.size();
      fclose(f);
      return ok;
   }
   return false;
}

// ------------------------------------------------------------------ captures

static bool readCap(const char *path, SidCapHeader &h, std::vector<SidCapRecord> &recs)
{
   FILE *f = fopen(path, "rb");
   if (!f) return false;
   bool ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, SidCapMagic, sizeof h.magic) && h.version == SidCapVersion;
   if (ok)
   {
      recs.resize(h.count);
      ok = !h.count || fread(recs.data(), sizeof(SidCapRecord), h.count, f) == h.count;
   }
   fclose(f);
   return ok;
}

static bool writeCap(const char *path, const SidCapHeader &h, const std::vector<SidCapRecord> &recs)
{
   FILE *f = fopen(path, "wb");
   if (!f) return false;
   bool ok = fwrite(&h, sizeof h, 1, f) == 1 && (recs.empty() || fwrite(recs.data(), sizeof(SidCapRecord), recs.size(), f) == recs.size());
   return fclose(f) == 0 && ok;
}

struct CallRec { uint32_t at; std::vector<BusWrite> w; };
struct Segment { std::vector<CallRec> calls; };   // the calls between two play markers

// Splits a log into segments at the play markers and each segment into calls by the
// host's rule (sidCutCalls). A run of writes with no gap over maxGap never spans two
// calls' cut points differently, so the runs are cut one at a time, which keeps every
// position inside sidCutCalls' 16 bits.
static std::vector<Segment> segmentLog(const std::vector<SidWrite> &log, uint32_t maxGap, uint32_t maxSpan,
                                       std::vector<uint32_t> &markers, bool &tooLong)
{
   std::vector<Segment> segs(1);
   std::vector<SidWrite> run;
   auto flush = [&]() {
      if (run.empty()) return;
      if (run.back().cycle - run.front().cycle > 0xFFFF || run.size() > 0xFFFF) tooLong = true;
      const uint16_t cap = (uint16_t)std::min<size_t>(run.size(), 0xFFFF);
      std::vector<SidCall> calls(cap);
      std::vector<BusWrite> writes(cap);
      SidFrame f{calls.data(), writes.data(), cap, cap, 0, 0, 0, 0, false};
      sidCutCalls(run.data(), (uint32_t)run.size(), run.front().cycle, maxGap, maxSpan, f);
      for (uint32_t c = 0; c < f.callCount; c++)
         segs.back().calls.push_back(CallRec{run.front().cycle + f.calls[c].at,
            std::vector<BusWrite>(f.writes + f.calls[c].first, f.writes + f.calls[c].first + f.calls[c].count)});
      run.clear();
   };
   for (const SidWrite &w : log)
   {
      if (w.addr == SidMachine::DRIVER_MARKER)
      {
         flush();
         markers.push_back(w.cycle);
         segs.emplace_back();
         continue;
      }
      if (!run.empty() && w.cycle - run.back().cycle > maxGap) flush();
      run.push_back(w);
   }
   flush();
   return segs;
}

static void printCall(const char *side, const CallRec *c)
{
   printf("  %s:", side);
   if (!c) { printf(" (none)\n"); return; }
   for (size_t i = 0; i < c->w.size() && i < 12; i++) printf(" +%u %04X=%02X", c->w[i].offset, c->w[i].addr, c->w[i].value);
   printf(c->w.size() > 12 ? " ...\n" : "\n");
}

static uint32_t bucket(uint32_t d) { return d < 2 ? 0 : d < 4 ? 1 : d < 8 ? 2 : d < 16 ? 3 : 4; }
static uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

// A tune that drives play itself (an RSID, a BASIC tune) leaves no play markers, and the
// emulation runs on past the capture's end, so the calls cannot be paired by count. The
// writes are paired in order instead, up to the first whose address differs, and cut into
// calls as captured (cc). Each call is judged as compareLogs judges one, and its start from
// the first call's start. The capture's last call is left out: its end may have cut it.
static int compareUnmarked(const std::vector<CallRec> &cc, const std::vector<SidWrite> &cap, const std::vector<SidWrite> &emuLog)
{
   std::vector<SidWrite> emu;
   for (const SidWrite &w : emuLog)
      if (w.addr != SidMachine::DRIVER_MARKER) emu.push_back(w);
   size_t paired = 0;
   while (paired < cap.size() && paired < emu.size() && cap[paired].addr == emu[paired].addr) paired++;
   printf("# no play markers in the capture: the tune drives play itself, so its writes are paired in order\n");
   printf("# writes: captured %zu, emulated %zu, paired %zu\n", cap.size(), emu.size(), paired);
   if (paired < cap.size() && paired < emu.size())
      printf("! write %zu: captured %04X=%02X, emulated %04X=%02X; no write after it is compared\n", paired,
             cap[paired].addr, cap[paired].value, emu[paired].addr, emu[paired].value);
   else if (paired < cap.size())
      printf("! the emulated log ends at write %zu\n", paired);

   uint64_t calls = 0, exact = 0, writes = 0, offsets = 0, startsMoved = 0;
   uint32_t hist[5] = {}, startHist[5] = {}, worstStart = 0, shown = 0;
   for (size_t i = 0, first = 0; i + 1 < cc.size() && first + cc[i].w.size() <= paired; first += cc[i].w.size(), i++)
   {
      calls++;
      CallRec e{emu[first].cycle, {}};
      bool same = true;
      uint32_t worst = 0;
      for (size_t k = 0; k < cc[i].w.size(); k++)
      {
         const SidWrite &a = cap[first + k], &b = emu[first + k];
         same = same && a.value == b.value;
         const uint32_t d = distance(a.cycle - cap[first].cycle, b.cycle - e.at);
         if (d > worst) worst = d;
         e.w.push_back(BusWrite{(uint16_t)(b.cycle - e.at), b.addr, b.value, 0});
      }
      const uint32_t moved = distance(cap[first].cycle - cap[0].cycle, emu[first].cycle - emu[0].cycle);
      if (moved) { startsMoved++; startHist[bucket(moved)]++; if (moved > worstStart) worstStart = moved; }
      if (!same) writes++;
      else if (worst) { offsets++; hist[bucket(worst)]++; }
      else { exact++; continue; }
      if (shown++ < 10)
      {
         printf("! call %zu: %s\n", i, same ? "offsets differ" : "writes differ");
         printCall("cap", &cc[i]);
         printCall("emu", &e);
      }
   }
   printf("# compare: play calls 0 calls %llu exact %llu writes-differ %llu offsets-differ %llu call-count-differs 0\n",
          (unsigned long long)calls, (unsigned long long)exact, (unsigned long long)writes, (unsigned long long)offsets);
   printf("# offsets differ by: 1 %u, 2-3 %u, 4-7 %u, 8-15 %u, 16+ %u\n", hist[0], hist[1], hist[2], hist[3], hist[4]);
   printf("# call starts moved from the first call's: %llu, by up to %u cycles; by 1 %u, 2-3 %u, 4-7 %u, 8-15 %u, 16+ %u\n",
          (unsigned long long)startsMoved, worstStart, startHist[0], startHist[1], startHist[2], startHist[3], startHist[4]);
   return 0;
}

// Play call by play call: the segments are paired in order, and inside each the calls
// in order. A call matches when its writes have the same addresses, values and order
// and the same offsets from the call's first; where only offsets differ, the largest
// difference goes into the histogram.
static int compareLogs(const std::vector<SidWrite> &cap, const std::vector<SidWrite> &emu, uint32_t maxGap, uint32_t maxSpan)
{
   std::vector<uint32_t> capMarks, emuMarks;
   bool tooLong = false;
   std::vector<Segment> c = segmentLog(cap, maxGap, maxSpan, capMarks, tooLong);
   std::vector<Segment> e = segmentLog(emu, maxGap, maxSpan, emuMarks, tooLong);
   if (tooLong) printf("# a run of writes longer than 65,535 cycles: its offsets wrapped\n");
   if (capMarks.empty()) return compareUnmarked(c[0].calls, cap, emu);
   // Only segments that ended in a marker on both sides: each log's last one was cut off
   // by its end.
   const size_t n = std::min(capMarks.size(), emuMarks.size());

   uint64_t calls = 0, exact = 0, writes = 0, offsets = 0, shape = 0, startsMoved = 0;
   uint32_t hist[5] = {}, worstStart = 0, shown = 0;
   for (size_t s = 0; s < n; s++)
   {
      const std::vector<CallRec> &cc = c[s].calls, &ec = e[s].calls;
      if (cc.size() != ec.size())
      {
         shape++;
         if (shown++ < 10)
         {
            printf("! play call %zu: %zu calls captured, %zu emulated\n", s, cc.size(), ec.size());
            for (size_t i = 0; i < std::max(cc.size(), ec.size()) && i < 4; i++)
            {
               printCall("cap", i < cc.size() ? &cc[i] : nullptr);
               printCall("emu", i < ec.size() ? &ec[i] : nullptr);
            }
         }
         continue;
      }
      for (size_t i = 0; i < cc.size(); i++)
      {
         calls++;
         const std::vector<BusWrite> &a = cc[i].w, &b = ec[i].w;
         bool same = a.size() == b.size();
         uint32_t worst = 0;
         for (size_t k = 0; same && k < a.size(); k++)
         {
            same = a[k].addr == b[k].addr && a[k].value == b[k].value;
            const uint32_t d = distance(a[k].offset, b[k].offset);
            if (d > worst) worst = d;
         }
         // Inside a play call (not before the first marker, where init and the first
         // play are as far apart as the raster happened to be), each call's start
         // from the call's first keeps the tune's own spacing.
         if (s > 0 && i > 0)
         {
            const uint32_t d = distance(cc[i].at - cc[0].at, ec[i].at - ec[0].at);
            if (d) { startsMoved++; if (d > worstStart) worstStart = d; }
         }
         if (!same) writes++;
         else if (worst) { offsets++; hist[bucket(worst)]++; }
         else { exact++; continue; }
         if (shown++ < 10)
         {
            printf("! play call %zu, call %zu: %s\n", s, i, same ? "offsets differ" : "writes differ");
            printCall("cap", &cc[i]);
            printCall("emu", &ec[i]);
         }
      }
   }
   printf("# compare: play calls %zu calls %llu exact %llu writes-differ %llu offsets-differ %llu call-count-differs %llu\n",
          n, (unsigned long long)calls, (unsigned long long)exact, (unsigned long long)writes, (unsigned long long)offsets,
          (unsigned long long)shape);
   printf("# offsets differ by: 1 %u, 2-3 %u, 4-7 %u, 8-15 %u, 16+ %u\n", hist[0], hist[1], hist[2], hist[3], hist[4]);
   printf("# call starts inside a play call moved: %llu, by up to %u cycles\n", (unsigned long long)startsMoved, worstStart);
   const size_t periods = std::min(capMarks.size(), emuMarks.size());
   if (periods > 1)
   {
      uint64_t sumC = 0, sumE = 0;
      uint32_t minC = UINT32_MAX, maxC = 0, worst = 0;
      for (size_t k = 1; k < periods; k++)
      {
         const uint32_t pc = capMarks[k] - capMarks[k - 1], pe = emuMarks[k] - emuMarks[k - 1];
         sumC += pc; sumE += pe;
         if (pc < minC) minC = pc;
         if (pc > maxC) maxC = pc;
         const uint32_t d = distance(pc, pe);
         if (d > worst) worst = d;
      }
      printf("# play period: captured mean %.2f min %u max %u, emulated mean %.2f, largest difference %u cycles over %zu periods\n",
             (double)sumC / (periods - 1), minC, maxC, (double)sumE / (periods - 1), worst, periods - 1);
   }
   return 0;
}

int main(int argc, char **argv)
{
   const char *path = nullptr;
   int song = -1, rows = 3000, maxFrames = -1, clock = 0;
   bool trace = false, rowsPerFrame = false, rowsSet = false, flatIo = false, fixedReads = false, ioReads = false, zeroRegs = false, fastIdle = true, lazyCia = true, badlines = true, spriteDma = true, volumePreset = true;
   bool chip8580 = false;
   bool calls = false, callList = false, native = false, blank = false, silence = false;
   const char *writeCapPath = nullptr, *comparePath = nullptr, *romDir = nullptr, *lengthsPath = nullptr, *stilPath = nullptr,
              *bugPath = nullptr;
   long maxGap = -1, maxSpanArg = -1, lengthArg = 0;
   int slotCalls = 1024, slotWrites = 1 << 15;
   for (int i = 1; i < argc; i++)
   {
      std::string a = argv[i];
      auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : ""; };
      if (a == "-a") song = atoi(next());
      else if (a == "-n") rows = atoi(next());
      else if (a == "-t") rows = atoi(next()) * 50;
      else if (a == "--rows") { rowsPerFrame = !strcmp(next(), "frames"); rowsSet = true; }
      else if (a == "--pal") clock = 1;
      else if (a == "--ntsc") clock = 2;
      else if (a == "--trace") trace = true;
      else if (a == "--max-frames") maxFrames = atoi(next());
      else if (a == "--flat-io") flatIo = true;
      else if (a == "--fixed-reads") fixedReads = true;
      else if (a == "--chip") chip8580 = std::string(next()) == "8580";
      else if (a == "--io-reads") { ioReads = true; trace = true; }
      else if (a == "--zero-regs") zeroRegs = true;
      else if (a == "--no-fast-idle") fastIdle = false;
      else if (a == "--no-lazy-cia") lazyCia = false;
      else if (a == "--no-badlines") badlines = false;
      else if (a == "--no-sprite-dma") spriteDma = false;
      else if (a == "--no-volume-preset") volumePreset = false;
      else if (a == "--calls") calls = callList = true;
      else if (a == "--call-stats") calls = true;
      else if (a == "--max-gap") maxGap = atol(next());
      else if (a == "--max-span") maxSpanArg = atol(next());
      else if (a == "--slot-calls") slotCalls = atoi(next());
      else if (a == "--slot-writes") slotWrites = atoi(next());
      else if (a == "--native") native = true;
      else if (a == "--blank") blank = true;
      else if (a == "--write-cap") writeCapPath = next();
      else if (a == "--compare") comparePath = next();
      else if (a == "--roms") romDir = next();
      else if (a == "--songlengths") lengthsPath = next();
      else if (a == "--stil") stilPath = next();
      else if (a == "--buglist") bugPath = next();
      else if (a == "--silence") silence = true;
      else if (a == "--length") lengthArg = atol(next());
      else if (a[0] == '-') { usage(); return 2; }
      else path = argv[i];
   }
   if (!path) { usage(); return 2; }

   // A comparison emulates what was captured: the song, the machine's standard (not
   // the tune's), and the screen the prologue left.
   SidCapHeader capHead{};
   std::vector<SidCapRecord> capRecs;
   if (comparePath)
   {
      if (!readCap(comparePath, capHead, capRecs)) { fprintf(stderr, "cannot read capture %s\n", comparePath); return 1; }
      song = capHead.song;
      clock = (capHead.flags & SidCapNtsc) ? 2 : 1;
      blank = !(capHead.flags & SidCapScreenOn);
      native = true;
   }
   if (writeCapPath) native = true;

   FILE *f = fopen(path, "rb");
   if (!f) { fprintf(stderr, "cannot open %s\n", path); return 1; }
   std::vector<uint8_t> file;
   uint8_t buf[4096];
   for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) file.insert(file.end(), buf, buf + n);
   fclose(f);

   SidHeader h;
   if (!sidParse(file.data(), (uint32_t)file.size(), h)) { printf("# unsupported: header rejected\n"); return 3; }
   if (song < 0) song = h.startSong - 1;
   uint32_t lengthMs = (uint32_t)lengthArg;   // the song's, 0 for none
   std::string hvscPath;
   if (lengthsPath && !printLengths(lengthsPath, file, h, (uint16_t)song, lengthMs, hvscPath)) return 1;
   if (stilPath && !printStil(stilPath, bugPath, path, hvscPath, h)) return 1;
   if ((lengthsPath || stilPath) && !silence) return 0;
   if (h.basic && !romDir) { printf("# unsupported: C64 BASIC tune without --roms\n"); return 3; }
   if (song >= h.songs) { printf("# no such song\n"); return 2; }
   const bool ntsc = clock ? clock == 2 : h.clock == 2;

   std::vector<uint8_t> ram(0x10000), kernal(0x2000), basic(0x2000), color(0x400);
   std::vector<SidWrite> writes(1 << 16);
   std::vector<SidRead> reads(ioReads ? 1 << 16 : 0);
   SidMachineMem mem{ram.data(), kernal.data(), basic.data(), color.data()};
   if (romDir)
   {
      if (!readRom(romDir, {"kernal", "kernal-901227-03.bin"}, kernal) || !readRom(romDir, {"basic", "basic-901226-01.bin"}, basic))
      {
         fprintf(stderr, "cannot read the ROMs in %s\n", romDir);
         return 1;
      }
      if (!SidMachine::romsUsable(kernal.data(), basic.data())) { fprintf(stderr, "the ROMs in %s are not a C64's KERNAL and BASIC\n", romDir); return 1; }
      mem.realRoms = true;
   }
   SidMachine m;
   m.init(mem, ntsc);
   if (!m.load(h)) { printf("# unsupported: no free page for the driver\n"); return 3; }
   m.setWriteBuffer(writes.data(), (uint32_t)writes.size());
   m.flatIo = flatIo;
   m.fixedReads = fixedReads;
   m.sidChip = chip8580 ? SidSynth::Mos8580 : SidSynth::Mos6581;
   m.zeroRegsAtPlay = zeroRegs;
   m.fastIdle = fastIdle;
   m.lazyCia = lazyCia;
   m.badlines = badlines;
   m.spriteDma = spriteDma;
   m.volumePreset = volumePreset && !native && !comparePath && !writeCapPath;   // a capture's chips start from a reset
   if (ioReads) m.setReadLog(reads.data(), (uint32_t)reads.size());
   if (native) m.startNative((uint8_t)song, blank);
   else m.start((uint8_t)song);

   if (writeCapPath || comparePath)
   {
      // One log for the whole run, markers included, never cleared.
      const uint32_t frames = comparePath ? capHead.cycles / m.cyclesPerFrame() + 2 : (uint32_t)rows;
      std::vector<SidWrite> log(comparePath ? capRecs.size() * 2 + 65536 : (size_t)frames * 512 + 4096);
      m.recordMarker = true;
      m.setWriteBuffer(log.data(), (uint32_t)log.size());
      for (uint32_t i = 0; i < frames; i++) m.runFrame();
      if (m.writeOverflow()) printf("# write buffer overflow: the emulated log is cut short\n");
      log.resize(m.writeCount());
      if (writeCapPath)
      {
         SidCapHeader hd{};
         memcpy(hd.magic, SidCapMagic, sizeof hd.magic);
         hd.version = SidCapVersion;
         hd.flags = (uint8_t)((ntsc ? SidCapNtsc : 0) | (blank ? 0 : SidCapScreenOn));
         hd.song = (uint8_t)song;
         hd.count = (uint32_t)log.size();
         hd.cycles = m.cycle();
         std::vector<SidCapRecord> recs;
         for (const SidWrite &w : log) recs.push_back(SidCapRecord{w.cycle, w.addr, w.value, 0});
         if (!writeCap(writeCapPath, hd, recs)) { fprintf(stderr, "cannot write %s\n", writeCapPath); return 1; }
         printf("# wrote %u writes over %u cycles to %s\n", hd.count, hd.cycles, writeCapPath);
         return 0;
      }
      std::vector<SidWrite> cap;
      for (const SidCapRecord &r : capRecs) cap.push_back(SidWrite{r.cycle, r.addr, r.value});
      printf("# capture: %s song %u, %u writes over %u cycles, screen %s\n", ntsc ? "NTSC" : "PAL", (unsigned)song + 1,
             capHead.count, capHead.cycles, blank ? "off" : "on");
      return compareLogs(cap, log, maxGap >= 0 ? (uint32_t)maxGap : SidFramePair().maxGap,
                         maxSpanArg >= 0 ? (uint32_t)maxSpanArg : SidFramePair().maxSpan);
   }

   if (!rowsSet) rowsPerFrame = !m.driverCallsPlay();
   if (maxFrames < 0) maxFrames = rows * 4;

   printf("# %s v%u load $%04X-$%04X init $%04X play $%04X songs %u start %u clock %s%s speed %s driver $%04X rows %s\n",
          h.rsid ? "RSID" : "PSID", h.version, h.loadAddr, h.loadEnd, h.initAddr, h.playAddr, h.songs, h.startSong,
          ntsc ? "NTSC" : "PAL", clock ? " (forced)" : "", sidSpeedIsCia(h, (uint16_t)song) ? "CIA" : "VBI",
          m.driverPage() << 8, rowsPerFrame ? "frames" : "calls");
   printf("# name \"%s\" author \"%s\" released \"%s\"\n", h.name, h.author, h.released);
   if (romDir && h.rsid && !m.realRoms()) printf(h.basic ? "# the ROMs' boot timed out: a BASIC tune cannot run\n" : "# the ROMs' boot timed out: the tune runs on the pseudo-KERNAL\n");

   if (silence)
   {
      const uint32_t clockHz = ntsc ? 1022727 : 985248;
      const long second = (long)((double)clockHz / m.cyclesPerFrame());
      SidSilence detect;
      detect.reset(m.cycle(), sidExtraAddr(h.sid2Addr), sidExtraAddr(h.sid3Addr));
      SidSongEnd off, again;
      off.start(lengthMs, m.cyclesPerFrame(), clockHz);
      again.start(lengthMs, m.cyclesPerFrame(), clockHz);
      Spans heard, audible;
      long endAt = -1, restartAt = -1;
      for (long i = 0; i < rows; i++)
      {
         m.clearWrites();
         m.runFrame();
         for (uint32_t k = 0; k < m.writeCount(); k++) detect.write(writes[k].addr, writes[k].value, writes[k].cycle);
         const uint8_t flags = detect.endFrame(m.cycle());
         heard.frame(i, flags & SidSilence::Heard, second);
         audible.frame(i, flags & SidSilence::Audible, second);
         if (endAt < 0 && off.frame(flags, SidSongEnd::Off, true) != SidSongEnd::Play) endAt = i + 1;
         if (restartAt < 0 && again.frame(flags, SidSongEnd::Song, true) == SidSongEnd::Restart) restartAt = i + 1;
      }
      heard.end(rows, second);
      audible.end(rows, second);
      printf("# heard: first %ld last %ld silences %s\n", heard.first, heard.last, heard.list.c_str());
      printf("# audible: first %ld last %ld silences %s\n", audible.first, audible.last, audible.list.c_str());
      printf("# length %lu ms%s: ends after frame %ld; in Song mode, starts again after frame %ld\n", (unsigned long)off.lengthMs(),
             off.timed() ? "" : " (default)", endAt, restartAt);
      return 0;
   }

   if (calls)
   {
      // Frames as the host gets them: through the pair, both slots filled before one is taken.
      std::vector<SidCall> callBuf[2] = {std::vector<SidCall>(slotCalls), std::vector<SidCall>(slotCalls)};
      std::vector<BusWrite> busBuf[2] = {std::vector<BusWrite>(slotWrites), std::vector<BusWrite>(slotWrites)};
      SidFramePair pair;
      auto slot = [&](int i) { return SidFrame{callBuf[i].data(), busBuf[i].data(), (uint16_t)callBuf[i].size(), (uint16_t)busBuf[i].size(), 0, 0, 0, 0, false, 0}; };
      pair.init(slot(0), slot(1), writes.data(), (uint32_t)writes.size());
      if (maxGap >= 0) pair.maxGap = (uint32_t)maxGap;
      if (maxSpanArg >= 0) pair.maxSpan = (uint32_t)maxSpanArg;
      uint64_t nCalls = 0, nWrites = 0, held = 0, cycles = 0;
      uint32_t maxSpan = 0, maxCalls = 0, maxWrites = 0, overflows = 0;
      for (int frame = 0; frame < rows; frame++)
      {
         while (pair.produce(m)) ;
         const SidFrame &f = *pair.front();
         if (callList) printf("F %u %u %u %u %u\n", f.number, f.startCycle, f.callCount, f.writeCount, f.overflow ? 1 : 0);
         for (uint32_t c = 0; c < f.callCount; c++)
         {
            const SidCall &call = f.calls[c];
            if (callList)
            {
               printf("C %u %u %u\n", call.at, call.span, call.count);
               for (uint32_t i = call.first; i < (uint32_t)call.first + call.count; i++)
                  printf("W %u %04X %02X\n", f.writes[i].offset, f.writes[i].addr, f.writes[i].value);
            }
            held += call.span + 1u;
            if (call.span > maxSpan) maxSpan = call.span;
         }
         nCalls += f.callCount;
         nWrites += f.writeCount;
         cycles += m.cyclesPerFrame();
         if (f.callCount > maxCalls) maxCalls = f.callCount;
         if (f.writeCount > maxWrites) maxWrites = f.writeCount;
         if (f.overflow) overflows++;
         pair.release();
      }
      printf("# calls: frames %d gap %u span %u calls %llu writes %llu held %llu of %llu cycles, max span %u, max calls/frame %u, max writes/frame %u, overflowed frames %u\n",
             rows, pair.maxGap, pair.maxSpan, (unsigned long long)nCalls, (unsigned long long)nWrites, (unsigned long long)held,
             (unsigned long long)cycles, maxSpan, maxCalls, maxWrites, overflows);
      return 0;
   }

   int printed = 0, frames = 0;
   uint32_t seenCalls = 0;
   bool overflowed = false;   // a frame held more writes than the buffer; the writes are cleared per frame
   auto row = [&]() {
      printf("%d", printed);
      for (int r = 0; r < 25; r++) printf(" %02X", m.sidRegs()[r]);
      printf("\n");
      printed++;
   };
   while (printed < rows && frames < maxFrames)
   {
      if (trace)
      {
         m.clearWrites();
         m.clearReads();
         m.runFrame();
         if (ioReads)
         {
            for (uint32_t i = 0; i < m.readCount(); i++) printf("%u %04X %04X %02X\n", reads[i].cycle, reads[i].pc, reads[i].addr, reads[i].value);
            frames++; printed = frames; continue;
         }
         for (uint32_t i = 0; i < m.writeCount(); i++) printf("%u %04X %02X\n", writes[i].cycle, writes[i].addr, writes[i].value);
         if (m.writeOverflow()) printf("# write buffer overflow in frame %d\n", frames);
         frames++;
         printed = frames;
         continue;
      }
      if (rowsPerFrame) { m.clearWrites(); m.runFrame(); frames++; overflowed |= m.writeOverflow(); row(); continue; }
      for (uint32_t n = m.cyclesPerFrame(); n && printed < rows; n--)
      {
         m.tick();
         if (m.playCalls() != seenCalls) { seenCalls = m.playCalls(); row(); }
      }
      frames++;
      overflowed |= m.writeOverflow();
      // A tune whose init installs its own interrupt handler never comes back
      // through the driver, so its play address is never called by it; its
      // writes still happen, so from here on a row is a frame.
      if (frames == 50 && m.playCalls() == 0 && m.writeCount() > 0)
      {
         printf("# play is driven by the tune's own interrupt; rows are frames from frame %d\n", frames);
         rowsPerFrame = true;
      }
      if (!rowsPerFrame) m.clearWrites();
   }
   if (!trace && overflowed) printf("# write buffer overflow: a frame held more than %u SID writes\n", (unsigned)writes.size());
   if (!trace && m.mirrorWrites()) printf("# %u SID writes went through mirror addresses\n", m.mirrorWrites());
   if (!trace && m.portReads()) printf("# %u reads of $00/$01 by the tune\n", m.portReads());
   if (trace) printf("# %u idle cycles skipped\n", m.idleCyclesSkipped());
   if (trace) printf("# %u CIA cycles left untouched\n", m.ciaCyclesUntouched());
   if (!trace && printed < rows)
   {
      const SidMachine::Probe q = m.probe();
      // A play routine that spends frames in delay loops is slow, not stuck; a
      // game's "play" that waits on its own interrupt is what shows up as never called.
      if (printed) printf("# slow: %d rows in %d frames\n", printed, frames);
      else printf("# stopped after %d frames with %d rows: play was not called\n", frames, printed);
      printf("# cpu pc=$%04X sp=$%04X p=$%02X $01=$%02X $0314=$%04X | vic mask=$%02X irq=$%02X line=%u | cia1 imr=$%02X icr=$%02X cra=$%02X latch=$%04X | writes=%u\n",
             q.pc, q.sp, q.p, q.port, q.irqVector, q.vicMask, q.vicIrq, m.rasterLine(), q.cia1Imr, q.cia1Icr, q.cia1Cra, q.cia1Latch, m.writeCount());
      printf("# code at pc:");
      for (int i = 0; i < 12; i++) printf(" %02X", m.ram((uint16_t)(q.pc + i)));
      printf("\n");
   }
   return 0;
}
