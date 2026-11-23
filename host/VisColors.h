// SPDX-License-Identifier: MIT
//
// Each voice's color, the same in every view: the bright shade while its gate is on, the dark
// one once it is released and its envelope fades. A voice muted on the chip has its name in
// dark grey and what it draws in grey: still drawn, as the tune still plays it, but not heard.
#pragma once
#include <stdint.h>

namespace VisColors
{
   static const uint8_t Voice[3] = {14, 13, 10};     // light blue, light green, light red
   static const uint8_t Released[3] = {6, 5, 2};     // blue, green, red
   static inline uint8_t voice(uint8_t v, bool gate) { return gate ? Voice[v] : Released[v]; }
   enum : uint8_t { MutedName = 11, MutedDrawn = 12 };   // dark grey, grey
   static inline uint8_t name(uint8_t v, uint8_t muted, bool gate = true) { return (muted >> v) & 1 ? MutedName : voice(v, gate); }
   static inline uint8_t drawn(uint8_t v, uint8_t muted, bool gate = true) { return (muted >> v) & 1 ? MutedDrawn : voice(v, gate); }
}
