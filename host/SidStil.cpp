// SPDX-License-Identifier: MIT
// See SidStil.h.
#include <string.h>
#include "SidStil.h"
#include "SidCanvas.h"
// Thread-mode work at launch and on a page turn: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

static inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c; }

FLASHMEM void SidStilFinder::begin(const char *path, char *buf, uint16_t at, uint16_t cap, bool grouped)
{
   path_ = path;
   pathLen_ = (uint16_t)strlen(path);
   const char *slash = strrchr(path, '/');
   folderLen_ = slash ? (uint16_t)(slash - path + 1) : 0;
   buf_ = buf;
   at_ = at;
   cap_ = cap;
   tune_ = folder_ = SidStilEntry{};
   open_ = nullptr;
   state_ = LineStart;
   grouped_ = grouped;
   seenFolder_ = false;
}

FLASHMEM void SidStilFinder::close()
{
   open_ = nullptr;
   if (tune_.found && folder_.found) state_ = Done;
}

// A path line ends: the tune's entry or its folder's starts, or the search has passed the folder.
FLASHMEM void SidStilFinder::endPath()
{
   state_ = LineStart;
   const bool inFolder = prefixOk_ && col_ >= folderLen_ && !slashAfter_;
   if (grouped_ && folderLen_)
   {
      if (inFolder) seenFolder_ = true;
      else if (seenFolder_) { state_ = Done; return; }
   }
   SidStilEntry *e = prefixOk_ && restOk_ && col_ == pathLen_ ? &tune_ : prefixOk_ && col_ == folderLen_ ? &folder_ : nullptr;
   if (!e || e->found) return;
   *e = SidStilEntry{at_, 0, true, false};
   open_ = e;
}

FLASHMEM bool SidStilFinder::feed(const char *p, size_t n)
{
   const char *const end = p + n;
   while (p < end && state_ != Done)
   {
      if (state_ == Skip || state_ == Copy)
      {
         const char *newline = (const char *)memchr(p, '\n', (size_t)(end - p));
         const char *const stop = newline ? newline + 1 : end;
         if (state_ == Copy)
         {
            const size_t want = (size_t)(stop - p), room = (size_t)(cap_ - at_);
            const size_t take = want < room ? want : room;
            memcpy(buf_ + at_, p, take);
            at_ = (uint16_t)(at_ + take);
            open_->len = (uint16_t)(open_->len + take);
            if (take < want) open_->cut = true;
         }
         p = stop;
         if (newline) state_ = LineStart;
         continue;
      }
      const char c = *p++;
      if (state_ == LineStart)
      {
         if (c == '/' || c == '#')
         {
            if (open_) close();
            if (state_ == Done) break;
            if (c == '#') { state_ = Skip; continue; }
            state_ = Path;
            col_ = 0;
            prefixOk_ = restOk_ = true;
            slashAfter_ = ended_ = false;
         }
         else
         {
            state_ = open_ && !open_->cut ? Copy : Skip;
            p--;   // the line's first character is copied with it
            continue;
         }
      }
      // A path line.
      if (c == '\n') { endPath(); continue; }
      if (c == ' ' || c == '\t' || c == '\r') { ended_ = true; continue; }
      if (ended_) { prefixOk_ = restOk_ = false; continue; }
      const char want = col_ < pathLen_ ? lower(path_[col_]) : 0;
      if (col_ < folderLen_) { if (lower(c) != want) prefixOk_ = false; }
      else
      {
         if (c == '/') slashAfter_ = true;
         if (lower(c) != want) restOk_ = false;
      }
      if (col_ < 0xFFFF) col_++;
   }
   return state_ == Done;
}

// ------------------------------------------------------------------ rows

namespace {

enum : int8_t { Unlabeled = -1, CommentField = 4 };

// The fields' names as the files spell them; COMMENT shows without its label.
const char FieldNames[6][8] PROGMEM = {"NAME", "AUTHOR", "TITLE", "ARTIST", "COMMENT", "BUG"};

struct Line { const char *p; size_t n; };

// The lines of an entry, without their line ends and trailing spaces.
struct Lines
{
   const char *p, *end;
   bool next(Line &l);
};

FLASHMEM bool Lines::next(Line &l)
{
   if (p >= end) return false;
   const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
   const char *stop = nl ? nl : end;
   l.p = p;
   p = nl ? nl + 1 : end;
   while (stop > l.p && (stop[-1] == '\r' || stop[-1] == ' ' || stop[-1] == '\t')) stop--;
   l.n = (size_t)(stop - l.p);
   return true;
}

// "(#n)": song n's block starts.
FLASHMEM bool songBlock(const Line &l, uint16_t &song)
{
   if (l.n < 4 || l.p[0] != '(' || l.p[1] != '#') return false;
   uint32_t n = 0;
   size_t i = 2;
   for (; i < l.n && l.p[i] >= '0' && l.p[i] <= '9'; i++) n = n * 10 + (uint32_t)(l.p[i] - '0');
   if (i == 2 || i >= l.n || l.p[i] != ')' || n > 0xFFFF) return false;
   song = (uint16_t)n;
   return true;
}

// A field's name right-aligned before a colon in column 7: its index, or Unlabeled.
FLASHMEM int8_t fieldName(const Line &l)
{
   if (l.n < 8 || l.p[7] != ':') return Unlabeled;
   size_t i = 0;
   while (i < 7 && l.p[i] == ' ') i++;
   for (int8_t f = 0; f < 6; f++)
   {
      const size_t len = strlen(FieldNames[f]);
      if (i + len == 7 && !memcmp(l.p + i, FieldNames[f], len)) return f;
   }
   return Unlabeled;
}

// Words into rows of 40 cells, counted, the window asked for kept.
struct Wrap
{
   uint16_t first, max, rows;
   SidStilRow *out;
   char cur[SidStilCols + 1];
   uint8_t len, kind;
   bool open;   // a row is started (it may still be empty: a label on its own)
   bool gap;    // a blank row goes before this part's first row

   void emit(const char *s, uint8_t n);
   void row();
   void part(uint8_t k)
   {
      kind = k;
      gap = rows > 0;
   }
   void field() { if (open) row(); open = true; }
   void put(char c);
   void word(const char *w, size_t n);
   void words(const char *p, size_t n);
   void end() { if (open) row(); }
};

FLASHMEM void Wrap::emit(const char *s, uint8_t n)
{
   if (rows >= first && rows - first < max && out)
   {
      SidStilRow &r = out[rows - first];
      memcpy(r.text, s, n);
      r.text[n] = 0;
      r.kind = kind;
   }
   rows++;
}

FLASHMEM void Wrap::row()
{
   if (gap) { emit("", 0); gap = false; }
   emit(cur, len);
   len = 0;
   open = false;
}

FLASHMEM void Wrap::put(char c)
{
   if (len == SidStilCols) row();
   open = true;
   cur[len++] = c;
}

static FLASHMEM uint8_t cells(uint8_t b) { return b < 0x80 ? 1 : (uint8_t)strlen(SidCanvas::plainLetters(b)); }

FLASHMEM void Wrap::word(const char *w, size_t n)
{
   uint32_t width = 0;
   for (size_t i = 0; i < n; i++) width += cells((uint8_t)w[i]);
   if (len && len + 1 + width > SidStilCols) row();
   if (len) put(' ');
   for (size_t i = 0; i < n; i++)
   {
      const uint8_t b = (uint8_t)w[i];
      if (b >= 0x80) for (const char *s = SidCanvas::plainLetters(b); *s; s++) put(*s);
      else put(b < 0x20 ? '?' : (char)b);
   }
}

FLASHMEM void Wrap::words(const char *p, size_t n)
{
   const char *const end = p + n;
   while (p < end)
   {
      while (p < end && (*p == ' ' || *p == '\t')) p++;
      const char *w = p;
      while (p < end && *p != ' ' && *p != '\t') p++;
      if (p > w) word(w, (size_t)(p - w));
   }
}

FLASHMEM bool hasSongBlocks(const char *buf, const SidStilEntry &e)
{
   Lines lines{buf + e.at, buf + e.at + e.len};
   Line l;
   uint16_t song;
   while (lines.next(l))
      if (songBlock(l, song)) return true;
   return false;
}

// Block `block` of an entry (0: before the first "(#n)"), each field from a new row.
FLASHMEM void block(Wrap &w, const char *buf, const SidStilEntry &e, uint16_t block)
{
   Lines lines{buf + e.at, buf + e.at + e.len};
   Line l;
   uint16_t at = 0;
   bool inField = false;
   while (lines.next(l))
   {
      if (!l.n) continue;
      uint16_t song;
      if (songBlock(l, song)) { at = song; inField = false; continue; }
      if (at != block) continue;
      const int8_t f = fieldName(l);
      if (f != Unlabeled)
      {
         w.field();
         if (f != CommentField)
         {
            char label[9];
            const size_t n = strlen(FieldNames[f]);
            memcpy(label, FieldNames[f], n);
            label[n] = ':';
            w.word(label, n + 1);
         }
         w.words(l.p + 8, l.n - 8);
      }
      else
      {
         if (!inField) w.field();
         w.words(l.p, l.n);
      }
      inField = true;
   }
   w.end();
}

FLASHMEM void cutNote(Wrap &w, const SidStilEntry &e)
{
   if (!e.cut) return;
   const uint8_t kind = w.kind;
   w.kind = StilNote;
   w.field();
   w.words("(the rest is too long to show)", 30);
   w.end();
   w.kind = kind;
}

// A tune's entry: the song's block, then the file's, or the whole entry when it has no song blocks.
FLASHMEM void tuneEntry(Wrap &w, const char *buf, const SidStilEntry &e, uint16_t song, uint8_t songKind, uint8_t fileKind)
{
   if (!e.found) return;
   if (hasSongBlocks(buf, e))
   {
      w.part(songKind);
      block(w, buf, e, song);
      w.part(fileKind);
      block(w, buf, e, 0);
   }
   else
   {
      w.part(songKind);
      block(w, buf, e, 0);
   }
   cutNote(w, e);
}

}   // namespace

FLASHMEM uint16_t sidStilRows(const SidStilText &t, uint16_t song, uint16_t first, uint16_t max, SidStilRow *out)
{
   Wrap w{};
   w.first = first;
   w.max = max;
   w.out = out;
   tuneEntry(w, t.buf, t.tune, song, StilSong, StilFile);
   if (t.folder.found)
   {
      w.part(StilFolder);
      block(w, t.buf, t.folder, 0);
      cutNote(w, t.folder);
   }
   tuneEntry(w, t.buf, t.bug, song, StilBug, StilBug);
   return w.rows;
}

// ------------------------------------------------------------------ the path

static FLASHMEM bool startsWith(const char *s, const char *prefix)
{
   for (; *prefix; s++, prefix++)
      if (lower(*s) != lower(*prefix)) return false;
   return true;
}

FLASHMEM const char *sidStilPath(const char *lengthsPath, const char *tunePath, const char *root, SidStilSource &source)
{
   source = StilFromLengths;
   if (lengthsPath && lengthsPath[0] == '/') return lengthsPath;
   source = StilBelowRoot;
   const size_t rootLen = root ? strlen(root) : 0;
   if (root && startsWith(tunePath, root) && tunePath[rootLen] == '/') return tunePath + rootLen;
   source = StilFromFolders;
   static const char Tops[3][12] PROGMEM = {"/MUSICIANS/", "/DEMOS/", "/GAMES/"};
   const char *last = nullptr;
   for (const char *s = tunePath; *s; s++)
      if (*s == '/')
         for (const char *top : Tops)
            if (startsWith(s, top)) last = s;
   if (last) return last;
   source = StilNoPath;
   return nullptr;
}
