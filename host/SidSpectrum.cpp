// SPDX-License-Identifier: MIT
// See SidSpectrum.h.
#include <string.h>
#include "SidSpectrum.h"
// Thread-mode work: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

namespace
{
   enum : uint8_t { Lp = 0x10, Bp = 0x20, Hp = 0x40, Voice3Off = 0x80 };   // $D418's high bits
   constexpr float Pi = 3.14159265f;
   constexpr float CutoffMinHz = 30, CutoffMaxHz = 12000;
   constexpr float DcOffset = 0.25f;   // the mixer's, which a volume write moves: volume digis
   // cos and sin of 2 pi / Size, to start the table's recurrence.
   constexpr double Cos1 = 0.9999811752826011, Sin1 = 0.006135884649154475;

   // sin(x) for 0 <= x <= pi / 2, to about 1e-4.
   FLASHMEM float sinApprox(float x)
   {
      const float x2 = x * x;
      return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42)));
   }

   // log2(x) for x > 0, to about 0.005: the exponent, and a quadratic over the mantissa.
   FLASHMEM float log2Approx(float x)
   {
      uint32_t i;
      memcpy(&i, &x, sizeof i);
      const int e = (int)((i >> 23) & 0xFF) - 127;
      i = (i & 0x7FFFFF) | 0x3F800000;
      float m;
      memcpy(&m, &i, sizeof m);
      return (float)e + (-0.34484843f * m + 2.02466578f) * m - 1.67487759f;
   }
}

FLASHMEM void SidSpectrum::init(const SidSpectrumMem &mem)
{
   m_ = mem;
   double c = 1, s = 0;
   for (uint16_t k = 0; k <= Size / 2; k++)
   {
      m_.cosine[k] = (float)c;
      const double next = c * Cos1 - s * Sin1;
      s = s * Cos1 + c * Sin1;
      c = next;
   }
   memset(m_.samples, 0, Size * sizeof(float));
   reset(0, 985248);
}

FLASHMEM void SidSpectrum::reset(uint32_t cycle, uint32_t clockHz)
{
   cps_ = (uint8_t)((clockHz + (uint32_t)SampleHz / 2) / (uint32_t)SampleHz);
   rate_ = (float)clockHz / cps_;
   next_ = cycle;
   fresh_ = 0;
   ic1_ = ic2_ = 0;
   cutoffLo_ = cutoffHi_ = routing_ = mode_ = 0;
   const float binHz = rate_ / Size;
   for (uint8_t b = 0; b < Bands; b++)
   {
      const float lo = bandHz(b) / binHz + 0.5f, hi = bandHz((uint8_t)(b + 1)) / binHz + 0.5f;
      lo_[b] = lo < 1 ? 1 : (uint16_t)lo;
      hi_[b] = (uint16_t)hi > lo_[b] ? (uint16_t)hi - 1 : lo_[b];
      if (hi_[b] >= Size / 2) hi_[b] = Size / 2 - 1;
   }
   write(0x15, cutoffLo_);   // the filter's coefficients for the new rate
}

FLASHMEM float SidSpectrum::bandHz(uint8_t b)
{
   float hz = LowHz;
   for (uint8_t i = 0; i < b; i++) hz *= BandRatio;
   return hz;
}

FLASHMEM uint8_t SidSpectrum::bandOf(float hz)
{
   uint8_t b = 0;
   for (float top = LowHz * BandRatio; b + 1 < Bands && top <= hz; top *= BandRatio) b++;
   return b;
}

FLASHMEM void SidSpectrum::write(uint8_t reg, uint8_t value)
{
   switch (reg)
   {
      case 0x15: cutoffLo_ = value & 7; break;
      case 0x16: cutoffHi_ = value; break;
      case 0x17: routing_ = value; break;
      case 0x18: mode_ = value; return;
      default: return;
   }
   const float hz = CutoffMinHz + ((cutoffHi_ << 3) | cutoffLo_) * ((CutoffMaxHz - CutoffMinHz) / 2047);
   // The cutoff stops short of half the rate, where the tangent grows without bound; that is
   // above the top band.
   const float limit = rate_ * 0.45f, x = Pi * (hz < limit ? hz : limit) / rate_;
   const float g = sinApprox(x) / sinApprox(Pi / 2 - x);
   k_ = 1.4f - (routing_ >> 4) * (0.9f / 15);
   a1_ = 1 / (1 + g * (g + k_));
   a2_ = g * a1_;
   a3_ = g * a2_;
}

FLASHMEM float SidSpectrum::sample(const SidSynth &model)
{
   float direct = 0, filtered = 0;
   for (uint8_t v = 0; v < 3; v++)
   {
      const bool routed = routing_ & (1 << v);
      if (v == 2 && (mode_ & Voice3Off) && !routed) continue;
      const float out = (float)((int)model.osc(v) - 128) * model.voice[v].level * (1.0f / (128 * 255));
      if (routed) filtered += out;
      else direct += out;
   }
   // A state-variable filter in its trapezoidal (zero-delay feedback) form: stable at any cutoff
   // below half the rate, where the simpler Chamberlin form is not.
   const float v3 = filtered - ic2_, band = a1_ * ic1_ + a2_ * v3, low = ic2_ + a2_ * ic1_ + a3_ * v3;
   ic1_ = 2 * band - ic1_;
   ic2_ = 2 * low - ic2_;
   const float high = filtered - k_ * band - low;
   const float through = ((mode_ & Lp) ? low : 0) + ((mode_ & Bp) ? band : 0) + ((mode_ & Hp) ? high : 0);
   return (direct + through + DcOffset) * (mode_ & 0x0F) * (1.0f / 15);
}

FLASHMEM void SidSpectrum::sampleTo(SidSynth &model, uint32_t cycle)
{
   if ((int32_t)(model.oscAt - next_) > 0)
   {
      next_ = model.oscAt;
      fresh_ = 0;
   }
   for (; (int32_t)(cycle - next_) > 0; next_ += cps_)
   {
      model.run(next_);
      m_.samples[pos_++ & (Size - 1)] = sample(model);
      if (fresh_ < Size) fresh_++;
   }
}

// In place over re and im, radix 2. The twiddles come from the cosine table:
// sin(2 pi k / Size) = cos(2 pi (k - Size / 4) / Size), for 0 <= k < Size / 2.
FLASHMEM void SidSpectrum::fft()
{
   float *re = m_.re, *im = m_.im;
   for (uint16_t i = 1, j = 0; i < Size; i++)
   {
      uint16_t bit = Size >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j)
      {
         const float t = re[i]; re[i] = re[j]; re[j] = t;
         const float u = im[i]; im[i] = im[j]; im[j] = u;
      }
   }
   for (uint16_t len = 2; len <= Size; len <<= 1)
   {
      const uint16_t half = len >> 1, step = Size / len;
      for (uint16_t j = 0; j < half; j++)
      {
         const uint16_t k = j * step;
         const float wr = m_.cosine[k], wi = -m_.cosine[k < Size / 4 ? Size / 4 - k : k - Size / 4];
         for (uint16_t i = j; i < Size; i += len)
         {
            const uint16_t o = i + half;
            const float vr = re[o] * wr - im[o] * wi, vi = re[o] * wi + im[o] * wr;
            re[o] = re[i] - vr;
            im[o] = im[i] - vi;
            re[i] += vr;
            im[i] += vi;
         }
      }
   }
}

FLASHMEM void SidSpectrum::analyze(float db[Bands])
{
   if (fresh_ < Size)
   {
      for (uint8_t b = 0; b < Bands; b++) db[b] = FloorDb;
      return;
   }
   // The mean is taken through the window, so none of the DC offset is left to leak into the
   // lowest bins.
   float mean = 0;
   for (uint16_t i = 0; i < Size; i++)
   {
      const float window = 0.5f - 0.5f * m_.cosine[i <= Size / 2 ? i : Size - i];
      m_.im[i] = window;
      mean += m_.samples[(pos_ + i) & (Size - 1)] * window;
   }
   mean /= Size / 2;   // the window's sum
   for (uint16_t i = 0; i < Size; i++)
   {
      m_.re[i] = (m_.samples[(pos_ + i) & (Size - 1)] - mean) * m_.im[i];
      m_.im[i] = 0;
   }
   fft();
   // A full-scale sine centered on a bin reads Size / 4 there through the window; one between two
   // bins reads up to 1.4 dB less.
   const float scale = 1 / ((Size / 4.0f) * (Size / 4.0f));
   for (uint8_t b = 0; b < Bands; b++)
   {
      float power = 0;
      for (uint16_t k = lo_[b]; k <= hi_[b]; k++)
      {
         const float p = m_.re[k] * m_.re[k] + m_.im[k] * m_.im[k];
         if (p > power) power = p;
      }
      power *= scale;
      db[b] = power > 1e-12f ? 3.0103f * log2Approx(power) : FloorDb;   // 10 log10(x) = 3.0103 log2(x)
   }
}

// ------------------------------------------------------------------ bars

FLASHMEM void SidBars::reset()
{
   memset(level, 0, sizeof level);
   memset(peak, 0, sizeof peak);
   memset(hold, 0, sizeof hold);
}

FLASHMEM void SidBars::update(const float db[SidSpectrum::Bands])
{
   for (uint8_t b = 0; b < SidSpectrum::Bands; b++)
   {
      const float x = (db[b] - FloorDb) * (Steps / -FloorDb) + 0.5f;
      const uint8_t now = x <= 0 ? 0 : x >= Steps ? (uint8_t)Steps : (uint8_t)x;
      level[b] = now >= level[b] ? now : (level[b] - now > FallSteps ? (uint8_t)(level[b] - FallSteps) : now);
      if (level[b] >= peak[b])
      {
         peak[b] = level[b];
         hold[b] = HoldFrames;
      }
      else if (hold[b]) hold[b]--;
      else peak[b]--;
   }
}

FLASHMEM uint8_t SidBars::cell(uint8_t level, uint8_t row)
{
   static const uint8_t Codes[9] PROGMEM = {0x20, 0x64, 0x6F, 0x79, 0x62, 0xF8, 0xF7, 0xE3, 0xA0};
   const int fill = (int)level - row * 8;
   return Codes[fill <= 0 ? 0 : fill >= 8 ? 8 : fill];
}

FLASHMEM uint8_t SidBars::peakMark(uint8_t peak)
{
   const uint8_t fill = (uint8_t)((peak + 7) % 8 + 1);   // 1-8: the peak's height in its row
   return fill >= 7 ? 0x63 : fill >= 3 ? 0x40 : 0x64;
}
