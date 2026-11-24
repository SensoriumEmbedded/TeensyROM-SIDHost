// SPDX-License-Identifier: MIT
// The host's keyboard decode (host/SidKeys.h): matrix scans to the keys GETIN would have given.
// Build: c++ -std=gnu++17 -I host tests/keys_test.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "SidKeys.h"

using namespace SidKeys;

// A scan with the keys at (column, row) down.
struct Scan
{
   uint8_t m[Columns];
   Scan() { memset(m, 0xFF, sizeof m); }
   Scan &down(uint8_t col, uint8_t row) { m[col] &= (uint8_t)~(1u << row); return *this; }
};

int main()
{
   const Scan none;
   Key k[8];

   // X, +, -, SPACE and C as GETIN returns them.
   assert(pressed(none.m, Scan().down(2, 7).m, k, 8) == 1 && k[0].code == 'X' && k[0].mods == 0);
   assert(pressed(none.m, Scan().down(5, 0).m, k, 8) == 1 && k[0].code == '+');
   assert(pressed(none.m, Scan().down(5, 3).m, k, 8) == 1 && k[0].code == '-');
   assert(pressed(none.m, Scan().down(7, 4).m, k, 8) == 1 && k[0].code == ' ');
   assert(pressed(none.m, Scan().down(2, 4).m, k, 8) == 1 && k[0].code == 'C');

   // SHIFT with C, from either SHIFT key; the shift alone is no key.
   assert(pressed(none.m, Scan().down(1, 7).m, k, 8) == 0);
   assert(pressed(none.m, Scan().down(1, 7).down(2, 4).m, k, 8) == 1 && k[0].code == 0xC3 && k[0].mods == ModShift);
   assert(pressed(none.m, Scan().down(6, 4).down(2, 4).m, k, 8) == 1 && k[0].code == 0xC3);
   // SHIFT held first, then C: the C is new, and shifted.
   assert(pressed(Scan().down(1, 7).m, Scan().down(1, 7).down(2, 4).m, k, 8) == 1 && k[0].code == 0xC3);

   // C= and CTRL only show in mods; RUN/STOP is a key.
   assert(pressed(none.m, Scan().down(7, 5).down(2, 7).m, k, 8) == 1 && k[0].code == 'X' && k[0].mods == ModCbm);
   assert(pressed(none.m, Scan().down(7, 2).m, k, 8) == 0);
   assert(pressed(none.m, Scan().down(7, 7).m, k, 8) == 1 && k[0].code == 0x03);

   // A key still down is not pressed again; a key let go and pressed is.
   const Scan x = Scan().down(2, 7);
   assert(pressed(x.m, x.m, k, 8) == 0);
   assert(pressed(none.m, x.m, k, 8) == 1);

   // Two at once come in matrix order; the room given caps them.
   const Scan two = Scan().down(7, 4).down(2, 7);
   assert(pressed(none.m, two.m, k, 8) == 2 && k[0].code == 'X' && k[1].code == ' ');
   assert(pressed(none.m, two.m, k, 1) == 1 && k[0].code == 'X');

   // Function keys and RETURN.
   assert(pressed(none.m, Scan().down(0, 4).m, k, 8) == 1 && k[0].code == 0x85);
   assert(pressed(none.m, Scan().down(0, 1).m, k, 8) == 1 && k[0].code == 0x0D);

   // Held, for the repeat: CRSR-RIGHT while down, CRSR-LEFT while SHIFT is held with it too.
   const Scan right = Scan().down(0, 2), left = Scan().down(0, 2).down(1, 7);
   assert(held(right.m, 0x1D) && !held(right.m, 0x9D) && held(left.m, 0x9D) && !held(left.m, 0x1D));
   assert(!held(none.m, 0x1D) && !held(Scan().down(1, 7).m, 0x01));

   puts("PASS: keys decode, shift, modifiers, edges and order");
   return 0;
}
