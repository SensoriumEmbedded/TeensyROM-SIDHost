// SPDX-License-Identifier: MIT
//
// Each voice's color, the same in every view: the bright shade while its gate is on, the dark
// one once it is released and its envelope fades.
#pragma once
#include <stdint.h>

namespace VisColors
{
   static const uint8_t Voice[3] = {14, 13, 10};     // light blue, light green, light red
   static const uint8_t Released[3] = {6, 5, 2};     // blue, green, red
   static inline uint8_t voice(uint8_t v, bool gate) { return gate ? Voice[v] : Released[v]; }
}
