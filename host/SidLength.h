// SPDX-License-Identifier: MIT
//
// Song lengths from HVSC's DOCUMENTS/Songlengths.md5, read as HVSC ships it. Since HVSC #71 the
// file is only the "new" format: a tune is keyed by the MD5 of the whole .sid file, one line
// `<32 hex digits>=<length> <length> ...`, a length per song as m:ss with an optional fraction of
// up to three digits; a `;` line before it names the tune's HVSC path, and `[Database]` heads the
// file. One tune in HVSC #81 has text after its only length, so a line ends at the first character
// that is not a length, and keeps the lengths before it.
//
// The MD5 follows RFC 1321's description. Plain C++17: the native tests compile it too.
#pragma once
#include <stddef.h>
#include <stdint.h>

struct SidMd5
{
   void begin();
   void add(const uint8_t *data, size_t n);
   void end(uint8_t digest[16]);
   static void of(const uint8_t *data, size_t n, uint8_t digest[16]);

private:
   uint32_t h_[4];
   uint64_t bytes_;
   uint8_t block_[64];
   void run(const uint8_t *block);
};

// Finds one tune's line in the database, fed in chunks of any size: a line may cross chunks.
class SidLengthFinder
{
public:
   enum : uint16_t { MaxSongs = 256 };   // a PSID's header limit
   enum : uint8_t { PathMax = 128 };     // HVSC #81's longest path is 94 characters

   // Lengths go to ms[0..cap), in milliseconds.
   void begin(const uint8_t md5[16], uint32_t *ms, uint16_t cap);
   // The next chunk. True once the tune's line is complete: nothing more is needed.
   bool feed(const char *data, size_t n);
   // The end of the file, which may end the tune's line without a newline.
   void finish();
   bool found() const { return found_; }
   uint16_t count() const { return count_; }   // the lengths found, songs 1-count
   // The HVSC path on the `;` line just before the tune's, "" if there is none or it is too long.
   const char *path() const { return found_ && pathOk_ ? path_ : ""; }

private:
   enum State : uint8_t { LineStart, Comment, Hash, Equals, Skip, Minutes, Seconds, Fraction, Between, Done };
   char want_[32];
   char path_[PathMax];
   uint8_t pathLen_;
   bool pathOk_;
   uint32_t *ms_;
   uint16_t cap_, count_;
   State state_;
   uint8_t col_;
   bool found_;
   uint32_t minutes_, seconds_, fraction_;
   uint8_t digits_, fractionDigits_;
   void store();
   void stop();
   void notOurs();
};

// "3:55" for 235,594 ms: the seconds rounded down. Out holds 12 characters.
void sidLengthText(uint32_t ms, char *out);
