// SPDX-License-Identifier: MIT
// Song lengths (host/SidLength.h): the MD5 against RFC 1321's test suite and fed in pieces, and
// a tune's line found in a database in HVSC's format however the file is cut into chunks, with the
// path on the comment line before it.
// Build: c++ -std=gnu++17 -I host tests/length_test.cpp host/SidLength.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "SidLength.h"

static std::string hexOf(const uint8_t d[16])
{
   char s[33];
   for (int i = 0; i < 16; i++) snprintf(s + 2 * i, 3, "%02x", d[i]);
   return s;
}

static std::string md5Hex(const std::string &s)
{
   uint8_t d[16];
   SidMd5::of((const uint8_t *)s.data(), s.size(), d);
   return hexOf(d);
}

static void bytesOf(const char *hex, uint8_t d[16])
{
   for (int i = 0; i < 16; i++)
   {
      unsigned v;
      sscanf(hex + 2 * i, "%2x", &v);
      d[i] = (uint8_t)v;
   }
}

struct Found { bool found, done; std::vector<uint32_t> ms; std::string path; };

// The database fed in chunks of `chunk` bytes (0: whole).
static Found find(const std::string &db, const char *md5, size_t chunk = 0, uint16_t cap = SidLengthFinder::MaxSongs)
{
   uint8_t d[16];
   bytesOf(md5, d);
   std::vector<uint32_t> ms(cap);
   SidLengthFinder f;
   f.begin(d, ms.data(), cap);
   bool done = false;
   if (!chunk) chunk = db.size() ? db.size() : 1;
   for (size_t at = 0; at < db.size() && !done; at += chunk)
      done = f.feed(db.data() + at, db.size() - at < chunk ? db.size() - at : chunk);
   if (!done) f.finish();
   ms.resize(f.count());
   return Found{f.found(), done, ms, f.path()};
}

static const char *const A = "0cc175b9c0f1b6a831c399e269772661", *const B = "900150983cd24fb0d6963f7d28e17f72",
                         *const C = "f96b697d7cb7938d525a2f31aaf161d0", *const D = "c3fcd3d76192e4007dfb496cca67e13b",
                         *const E = "d174ab98d277d9f5a5611c2c9f419d9f", *const F = "57edf4a22be3c955ac49da2e2107b67a",
                         *const G = "7707d6ae4e027c70eea2a935c2296f21", *const Missing = "d41d8cd98f00b204e9800998ecf8427e";

int main()
{
   // RFC 1321, A.5.
   assert(md5Hex("") == "d41d8cd98f00b204e9800998ecf8427e");
   assert(md5Hex("a") == A);
   assert(md5Hex("abc") == B);
   assert(md5Hex("message digest") == C);
   assert(md5Hex("abcdefghijklmnopqrstuvwxyz") == D);
   assert(md5Hex("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") == E);
   assert(md5Hex("12345678901234567890123456789012345678901234567890123456789012345678901234567890") == F);
   // Each side of the padding's edges, against Python's hashlib.
   assert(md5Hex(std::string(55, 'a')) == "ef1772b6dff9a122358552954ad0df65");
   assert(md5Hex(std::string(56, 'a')) == "3b0c8ac703f828b04c6c197006d17218");
   assert(md5Hex(std::string(57, 'a')) == "652b906d60af96844ebd21b674f35e93");
   assert(md5Hex(std::string(63, 'a')) == "b06521f39153d618550606be297466d5");
   assert(md5Hex(std::string(64, 'a')) == "014842d480b571495a4a0363793f7367");
   assert(md5Hex(std::string(65, 'a')) == "c743a45e0d2e6a95cb859adae0248435");

   // In pieces: a million a's, a thousand at a time; and pieces of every size across the 64-byte
   // blocks and the 56-byte padding edge give what the whole does.
   {
      SidMd5 m;
      m.begin();
      const std::string k(1000, 'a');
      for (int i = 0; i < 1000; i++) m.add((const uint8_t *)k.data(), k.size());
      uint8_t d[16];
      m.end(d);
      assert(hexOf(d) == G);
   }
   for (size_t length : { 55, 56, 57, 63, 64, 65, 119, 120, 1000 })
   {
      std::vector<uint8_t> data(length);
      uint32_t seed = 7;
      for (uint8_t &b : data) b = (uint8_t)((seed = seed * 1103515245 + 12345) >> 16);
      uint8_t whole[16];
      SidMd5::of(data.data(), data.size(), whole);
      for (size_t piece = 1; piece <= 70; piece++)
      {
         SidMd5 m;
         m.begin();
         for (size_t at = 0; at < length; at += piece) m.add(data.data() + at, length - at < piece ? length - at : piece);
         uint8_t d[16];
         m.end(d);
         assert(memcmp(d, whole, 16) == 0);
      }
   }

   // A database in HVSC's form: CRLF, a tune's path as a comment, lengths with fractions of one
   // to three digits (a fourth is dropped), the tune HVSC #81 has with text after its length, a line
   // cut short by a stray character, an empty line, upper-case hex, a near miss that differs only
   // by a digit added, a comment that holds a key, and a last line with no newline.
   std::string g;
   g += "[Database]\r\n; /" + std::string(A) + "=0:09\r\n";
   g += std::string(A) + "=1:17\r\n";
   g += "; /B.sid\r\n";
   g += std::string(B) + "=0:05.5 1:02.25 10:00.125 0:01.1234\r\n";
   g += std::string(C) + "=5:27.105/MUSICIANS/E/ET1999CC/BUZZER_ECHOED.SID\r\n";
   g += std::string(D) + "0=9:99\r\n";
   g += std::string(D) + "=1:00 2x 3:00\r\n";
   g += "\r\n";
   std::string upper = E;
   for (char &c : upper) if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
   g += upper + "=\r\n";
   g += std::string(F) + "=0:30 1:2 3:00\r\n";
   g += std::string(G) + "=2:00   3:00.5";

   // The path is the comment line's just before the tune's line; after another tune's line, none.
   struct Case { const char *md5; bool found, done; std::vector<uint32_t> ms; std::string path; };
   const Case cases[] = {
      { A, true, true, { 77000 }, "/" + std::string(A) + "=0:09" },
      { B, true, true, { 5500, 62250, 600125, 1123 }, "/B.sid" },
      { C, true, true, { 327105 }, "" },
      { D, true, true, { 60000 }, "" },
      { E, true, true, {}, "" },
      { F, true, true, { 30000, 62000, 180000 }, "" },   // "1:2" has a digit of seconds: 1:02
      { G, true, false, { 120000, 180500 }, "" },    // complete only at the end of the file
      { Missing, false, false, {}, "" },
   };
   for (const Case &c : cases)
      for (size_t chunk = 0; chunk <= 41; chunk++)   // every cut of every line, across a line's 32-digit key
      {
         const Found f = find(g, c.md5, chunk);
         assert(f.found == c.found && f.done == c.done);
         assert(f.ms == c.ms);
         assert(f.path == c.path);
      }

   // A path of 127 characters is kept, one of 128 is not; spaces around it are not part of it.
   {
      const std::string p127 = "/" + std::string(126, 'p'), p128 = p127 + "q";
      for (size_t chunk : { (size_t)0, (size_t)1, (size_t)5 })
      {
         assert(find("; " + p127 + "\r\n" + std::string(B) + "=0:01\r\n", B, chunk).path == p127);
         assert(find("; " + p128 + "\r\n" + std::string(B) + "=0:01\r\n", B, chunk).path == "");
         assert(find(";   /x.sid  \n" + std::string(B) + "=0:01\n", B, chunk).path == "/x.sid");
      }
   }

   // A stray character between lengths ends the line too.
   assert(find(std::string(B) + "=1:00 x 2:00\n", B).ms == std::vector<uint32_t>({ 60000 }));

   // LF alone, and the first line of the file.
   assert(find(std::string(A) + "=0:01\n" + std::string(B) + "=0:02\n", A).ms == std::vector<uint32_t>({ 1000 }));
   assert(find(std::string(A) + "=0:01\n" + std::string(B) + "=0:02\n", B).ms == std::vector<uint32_t>({ 2000 }));

   // The tune's line ends the search: what follows is never read.
   {
      uint8_t d[16];
      bytesOf(A, d);
      uint32_t ms[4];
      SidLengthFinder f;
      f.begin(d, ms, 4);
      const std::string head = std::string(A) + "=0:01 0:02\r\n";
      assert(f.feed(head.data(), head.size()) && f.count() == 2);
      assert(f.feed("garbage", 7) && f.count() == 2);
   }

   // 256 songs, a PSID's most, and more lengths than the table holds.
   {
      std::string line = std::string(B) + "=";
      for (int i = 0; i < 300; i++) line += (i ? " " : "") + std::to_string(i / 60) + ":" + (i % 60 < 10 ? "0" : "") + std::to_string(i % 60);
      line += "\r\n";
      const Found f = find(line, B, 100);
      assert(f.found && f.ms.size() == 256 && f.ms[0] == 0 && f.ms[255] == 255000);
      assert(find(line, B, 0, 3).ms == std::vector<uint32_t>({ 0, 1000, 2000 }));
   }

   char text[12];
   sidLengthText(235594, text);
   assert(strcmp(text, "3:55") == 0);
   sidLengthText(59999, text);
   assert(strcmp(text, "0:59") == 0);
   sidLengthText(3600000, text);
   assert(strcmp(text, "60:00") == 0);

   puts("PASS: song lengths");
   return 0;
}
