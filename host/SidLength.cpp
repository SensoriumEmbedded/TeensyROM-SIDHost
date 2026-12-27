// SPDX-License-Identifier: MIT
// See SidLength.h.
#include <stdio.h>
#include <string.h>
#include "SidLength.h"
// Thread-mode work at launch: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

// RFC 1321's T[i], the integer part of 2^32 * abs(sin(i + 1)), and the shifts of each round.
static const uint32_t Md5T[64] PROGMEM = {
   0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
   0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
   0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
   0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
   0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
   0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
   0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
   0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const uint8_t Md5Shift[16] PROGMEM = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };

FLASHMEM void SidMd5::begin()
{
   h_[0] = 0x67452301;
   h_[1] = 0xefcdab89;
   h_[2] = 0x98badcfe;
   h_[3] = 0x10325476;
   bytes_ = 0;
}

FLASHMEM void SidMd5::run(const uint8_t *p)
{
   uint32_t x[16];
   for (uint8_t i = 0; i < 16; i++)
      x[i] = p[4 * i] | p[4 * i + 1] << 8 | p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
   uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
   for (uint8_t i = 0; i < 64; i++)
   {
      uint32_t f;
      uint8_t k;
      switch (i >> 4)
      {
         case 0: f = (b & c) | (~b & d); k = i; break;
         case 1: f = (b & d) | (c & ~d); k = (uint8_t)((5 * i + 1) & 15); break;
         case 2: f = b ^ c ^ d; k = (uint8_t)((3 * i + 5) & 15); break;
         default: f = c ^ (b | ~d); k = (uint8_t)((7 * i) & 15); break;
      }
      f += a + Md5T[i] + x[k];
      const uint8_t s = Md5Shift[(i >> 4) * 4 + (i & 3)];
      a = d;
      d = c;
      c = b;
      b += (f << s) | (f >> (32 - s));
   }
   h_[0] += a;
   h_[1] += b;
   h_[2] += c;
   h_[3] += d;
}

FLASHMEM void SidMd5::add(const uint8_t *data, size_t n)
{
   const size_t have = bytes_ & 63;
   bytes_ += n;
   if (have)
   {
      const size_t take = n < 64 - have ? n : 64 - have;
      memcpy(block_ + have, data, take);
      data += take;
      n -= take;
      if (have + take < 64) return;
      run(block_);
   }
   for (; n >= 64; data += 64, n -= 64) run(data);
   memcpy(block_, data, n);
}

FLASHMEM void SidMd5::end(uint8_t digest[16])
{
   const uint64_t bits = bytes_ * 8;
   const size_t have = bytes_ & 63;
   const size_t padding = (have < 56 ? 56 : 120) - have;
   uint8_t tail[64 + 8] = { 0x80 };
   for (uint8_t i = 0; i < 8; i++) tail[padding + i] = (uint8_t)(bits >> (8 * i));
   add(tail, padding + 8);
   for (uint8_t i = 0; i < 16; i++) digest[i] = (uint8_t)(h_[i / 4] >> (8 * (i % 4)));
}

FLASHMEM void SidMd5::of(const uint8_t *data, size_t n, uint8_t digest[16])
{
   SidMd5 md5;
   md5.begin();
   md5.add(data, n);
   md5.end(digest);
}

FLASHMEM void SidLengthFinder::begin(const uint8_t md5[16], uint32_t *ms, uint16_t cap)
{
   static const char hex[] PROGMEM = "0123456789abcdef";
   for (uint8_t i = 0; i < 16; i++)
   {
      want_[2 * i] = hex[md5[i] >> 4];
      want_[2 * i + 1] = hex[md5[i] & 15];
   }
   ms_ = ms;
   cap_ = cap;
   count_ = 0;
   state_ = LineStart;
   col_ = 0;
   found_ = false;
   pathLen_ = 0;
   pathOk_ = false;
}

// The line is another tune's, and so is the path before it.
FLASHMEM void SidLengthFinder::notOurs()
{
   state_ = Skip;
   pathOk_ = false;
}

FLASHMEM void SidLengthFinder::store()
{
   static const uint16_t scale[4] PROGMEM = { 0, 100, 10, 1 };
   if (count_ < cap_) ms_[count_++] = (minutes_ * 60 + seconds_) * 1000 + fraction_ * scale[fractionDigits_];
}

// A length is complete once it has its seconds.
FLASHMEM void SidLengthFinder::stop()
{
   if ((state_ == Seconds && digits_) || state_ == Fraction) store();
   state_ = Done;
}

FLASHMEM bool SidLengthFinder::feed(const char *p, size_t n)
{
   const char *const end = p + n;
   while (p < end && state_ != Done)
   {
      if (state_ == Skip)
      {
         const char *newline = (const char *)memchr(p, '\n', (size_t)(end - p));
         if (!newline) return false;
         p = newline + 1;
         state_ = LineStart;
         continue;
      }
      const char c = *p++;
      const bool digit = c >= '0' && c <= '9';
      const bool space = c == ' ' || c == '\t' || c == '\r';
      if (c == '\n')
      {
         if (state_ == Comment)
         {
            while (pathLen_ && path_[pathLen_ - 1] == ' ') pathLen_--;
            path_[pathLen_] = 0;
         }
         if (state_ >= Minutes) stop();
         else state_ = LineStart;
         continue;
      }
      switch (state_)
      {
         case LineStart:
            if (c == ';')
            {
               state_ = Comment;
               pathLen_ = 0;
               pathOk_ = true;
               break;
            }
            col_ = 0;
            state_ = Hash;
            [[fallthrough]];
         case Hash:
            if ((c >= 'A' && c <= 'F' ? (char)(c + 'a' - 'A') : c) != want_[col_]) notOurs();
            else if (++col_ == 32) state_ = Equals;
            break;
         case Comment:
            if (c == '\r' || (!pathLen_ && c == ' ')) break;
            if (pathLen_ < PathMax - 1) path_[pathLen_++] = c;
            else pathOk_ = false;
            break;
         case Equals:
            if (c != '=') { notOurs(); break; }
            found_ = true;
            state_ = Between;
            break;
         case Between:
            if (space) break;
            if (!digit) { stop(); break; }
            minutes_ = (uint32_t)(c - '0');
            seconds_ = fraction_ = 0;
            digits_ = 1;
            fractionDigits_ = 0;
            state_ = Minutes;
            break;
         case Minutes:
            if (digit && digits_ < 4) { minutes_ = minutes_ * 10 + (uint32_t)(c - '0'); digits_++; }
            else if (c == ':') { digits_ = 0; state_ = Seconds; }
            else stop();
            break;
         case Seconds:
            if (digit && digits_ < 2) { seconds_ = seconds_ * 10 + (uint32_t)(c - '0'); digits_++; }
            else if (c == '.' && digits_) state_ = Fraction;
            else if (space && digits_) { store(); state_ = Between; }
            else stop();
            break;
         case Fraction:
            if (digit) { if (fractionDigits_ < 3) { fraction_ = fraction_ * 10 + (uint32_t)(c - '0'); fractionDigits_++; } }
            else if (space) { store(); state_ = Between; }
            else stop();
            break;
         default:
            break;
      }
   }
   return state_ == Done;
}

FLASHMEM void SidLengthFinder::finish()
{
   if (state_ >= Minutes) stop();
}

FLASHMEM void sidLengthText(uint32_t ms, char *out)
{
   const uint32_t s = ms / 1000;
   snprintf(out, 12, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}
