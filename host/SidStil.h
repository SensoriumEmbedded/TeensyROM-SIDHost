// SPDX-License-Identifier: MIT
//
// A tune's text from HVSC's DOCUMENTS/STIL.txt, and its known bugs from BUGlist.txt, which has the
// same format (STIL.faq, section 4). An entry is a line holding the tune's HVSC path, or a folder's
// path ending in '/' for every tune in that folder, then its fields. A field line has its name
// right-aligned before a colon in column 7 (NAME, AUTHOR, TITLE, ARTIST, COMMENT; BUG in
// BUGlist.txt), and the lines after it that are not fields continue it. "(#n)" starts song n's
// block; what comes before the first is the whole file's. Lines starting with '#' are comments.
// STIL.txt keeps each folder's entries together but is not sorted, so a search reads until it has
// passed the tune's folder.
//
// Plain C++17: the native tests compile it too.
#pragma once
#include <stddef.h>
#include <stdint.h>

// One entry's lines, as the file has them, in the caller's buffer.
struct SidStilEntry
{
   uint16_t at, len;
   bool found;
   bool cut;   // the buffer ran out: the lines after len are missing
};

// Finds a tune's entry and its folder's entry, fed in chunks of any size: a line may cross chunks.
class SidStilFinder
{
public:
   // path is the tune's HVSC path, such as "/MUSICIANS/H/Hubbard_Rob/Commando.sid", compared without
   // regard to case; it is kept by pointer. The entries' lines go into buf from at up to cap.
   // grouped: the file keeps each folder's entries together, as STIL.txt does, so the search ends
   // once it has passed the tune's folder.
   void begin(const char *path, char *buf, uint16_t at, uint16_t cap, bool grouped);
   // The next chunk. True once nothing more is needed.
   bool feed(const char *data, size_t n);
   const SidStilEntry &tune() const { return tune_; }
   const SidStilEntry &folder() const { return folder_; }
   uint16_t used() const { return at_; }   // where the next entry may go in buf

private:
   enum State : uint8_t { LineStart, Path, Copy, Skip, Done };
   const char *path_;
   char *buf_;
   uint16_t at_, cap_, pathLen_, folderLen_, col_;
   SidStilEntry tune_, folder_;
   SidStilEntry *open_;   // the entry being copied
   State state_;
   bool grouped_, seenFolder_;
   bool prefixOk_, restOk_, slashAfter_, ended_;   // the path line read so far
   void endPath();
   void close();
};

enum : uint8_t { SidStilCols = 40 };
// The host's room for a tune's three entries; HVSC #81's largest entry is 4,448 bytes.
enum : uint16_t { SidStilBytes = 8192 };

// What a row is part of, for its color.
enum SidStilKind : uint8_t { StilSong, StilFile, StilFolder, StilBug, StilNote };

struct SidStilRow
{
   char text[SidStilCols + 1];   // plain ASCII: accented letters as SidCanvas shows them
   uint8_t kind;
};

// What was found for one tune, in one buffer.
struct SidStilText
{
   const char *buf;
   SidStilEntry tune, folder, bug;
};

// A song's rows at 40 columns, from the first row asked for: its own block from the tune's entry
// (or the whole entry, when it has no song blocks), the file's comment, the folder's comment and
// the tune's BUGlist entry, a blank row between. Rows first to first + max - 1 go into out; returns
// how many rows the song has. song counts from 1.
uint16_t sidStilRows(const SidStilText &t, uint16_t song, uint16_t first, uint16_t max, SidStilRow *out);

// Where a tune's HVSC path came from.
enum SidStilSource : uint8_t { StilNoPath, StilFromLengths, StilBelowRoot, StilFromFolders };

// The tune's HVSC path for the search: the one Songlengths.md5 names for its MD5 if any, which
// follows a tune that was copied or renamed; else its path below root, the folder whose DOCUMENTS
// held the file (null if it came from elsewhere, "" for the card's own root); else its path from
// its last MUSICIANS, DEMOS or GAMES folder. Points into lengthsPath or tunePath; null if none.
const char *sidStilPath(const char *lengthsPath, const char *tunePath, const char *root, SidStilSource &source);
