// SPDX-License-Identifier: MIT
//
// The C64's keyboard as the host reads it. The stub runs with interrupts off, so the KERNAL
// never scans the keys; the host drives CIA 1 port A ($DC00) one column low at a time and reads
// the rows on port B ($DC01) itself, a 0 bit a key down. This turns two such scans into the keys
// pressed between them, as the codes GETIN would have returned. Plain C++17: the native tests
// compile it too.
#pragma once
#include <stddef.h>
#include <stdint.h>
// Thread-mode decoding: on the Teensy its code and tables stay in flash, not RAM1.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#define SIDKEYS_FLASH FLASHMEM __attribute__((noinline))
#else
#define PROGMEM
#define SIDKEYS_FLASH
#endif

namespace SidKeys
{
   enum : uint8_t { Columns = 8 };
   enum : uint8_t { ModShift = 1, ModCbm = 2, ModCtrl = 4 };   // as the KERNAL keeps them at $028D

   struct Key { uint8_t code, mods; };

   // The KERNAL's own decode tables ($EB81 and $EBC2), at column * 8 + row. The modifier keys'
   // entries are their $028D bits: they change the next key and are not keys of their own.
   static const uint8_t Plain[64] PROGMEM = {
      0x14, 0x0D, 0x1D, 0x88, 0x85, 0x86, 0x87, 0x11,   // DEL RETURN CRSR-RIGHT F7 F1 F3 F5 CRSR-DOWN
      0x33, 0x57, 0x41, 0x34, 0x5A, 0x53, 0x45, 0x01,   // 3 W A 4 Z S E LSHIFT
      0x35, 0x52, 0x44, 0x36, 0x43, 0x46, 0x54, 0x58,   // 5 R D 6 C F T X
      0x37, 0x59, 0x47, 0x38, 0x42, 0x48, 0x55, 0x56,   // 7 Y G 8 B H U V
      0x39, 0x49, 0x4A, 0x30, 0x4D, 0x4B, 0x4F, 0x4E,   // 9 I J 0 M K O N
      0x2B, 0x50, 0x4C, 0x2D, 0x2E, 0x3A, 0x40, 0x2C,   // + P L - . : @ ,
      0x5C, 0x2A, 0x3B, 0x13, 0x01, 0x3D, 0x5E, 0x2F,   // pound * ; HOME RSHIFT = up-arrow /
      0x31, 0x5F, 0x04, 0x32, 0x20, 0x02, 0x51, 0x03,   // 1 left-arrow CTRL 2 SPACE C= Q RUN/STOP
   };
   static const uint8_t Shifted[64] PROGMEM = {
      0x94, 0x8D, 0x9D, 0x8C, 0x89, 0x8A, 0x8B, 0x91,
      0x23, 0xD7, 0xC1, 0x24, 0xDA, 0xD3, 0xC5, 0x01,
      0x25, 0xD2, 0xC4, 0x26, 0xC3, 0xC6, 0xD4, 0xD8,
      0x27, 0xD9, 0xC7, 0x28, 0xC2, 0xC8, 0xD5, 0xD6,
      0x29, 0xC9, 0xCA, 0x30, 0xCD, 0xCB, 0xCF, 0xCE,
      0xDB, 0xD0, 0xCC, 0xDD, 0x3E, 0x5B, 0xBA, 0x3C,
      0xA9, 0xC0, 0x5D, 0x93, 0x01, 0x3D, 0xDE, 0x3F,
      0x21, 0x5F, 0x04, 0x22, 0xA0, 0x02, 0xD1, 0x83,
   };

   static inline bool isModifier(uint8_t index) { return Plain[index] <= ModCtrl && Plain[index] != 0x03; }
   static inline bool isDown(const uint8_t scan[Columns], uint8_t index) { return !(scan[index >> 3] & (1u << (index & 7))); }

   static SIDKEYS_FLASH uint8_t modifiers(const uint8_t scan[Columns])
   {
      uint8_t mods = 0;
      for (uint8_t i = 0; i < 64; i++)
         if (isDown(scan, i) && isModifier(i)) mods |= Plain[i];
      return mods;
   }

   // before and now: $DC01 read with column c driven low, at [c]. Writes the keys down in `now`
   // and up in `before` to out (room for n), in matrix order, each with the modifiers down in
   // `now`; returns how many. SHIFT picks the shifted code; C= and CTRL only show in mods.
   static SIDKEYS_FLASH size_t pressed(const uint8_t before[Columns], const uint8_t now[Columns], Key *out, size_t n)
   {
      const uint8_t mods = modifiers(now);
      size_t count = 0;
      for (uint8_t i = 0; i < 64 && count < n; i++)
      {
         const uint8_t bit = (uint8_t)(1u << (i & 7));
         if ((now[i >> 3] & bit) || !(before[i >> 3] & bit) || isModifier(i)) continue;
         out[count++] = Key{(mods & ModShift) ? Shifted[i] : Plain[i], mods};
      }
      return count;
   }

   // Whether a key down in `scan` gives `code` with the SHIFT state there: a key held for the
   // KERNAL's repeat, which stops when the key, or the SHIFT that made its code, is let go.
   static SIDKEYS_FLASH bool held(const uint8_t scan[Columns], uint8_t code)
   {
      const bool shift = modifiers(scan) & ModShift;
      for (uint8_t i = 0; i < 64; i++)
         if (isDown(scan, i) && !isModifier(i) && (shift ? Shifted[i] : Plain[i]) == code) return true;
      return false;
   }
}
