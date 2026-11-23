// SPDX-License-Identifier: MIT
// The spectrum (host/SidSpectrum.h): tones in their bands at their levels, harmonics, the
// envelope, volume and filter, a volume digi, voice 3 off, and the bars' rise, fall and peak.
// Build: c++ -std=gnu++17 -I host tests/spectrum_test.cpp host/SidSpectrum.cpp host/SidSynth.cpp
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "SidSpectrum.h"

enum : uint32_t { Pal = 985248, Ntsc = 1022727, Cps = 45 };   // Cps: PAL's cycles a sample
enum : uint8_t { Tri = 0x10, Saw = 0x20, Pulse = 0x40 };
typedef SidSpectrum Sp;

static float samples[Sp::Size], re[Sp::Size], im[Sp::Size], cosine[Sp::Size / 2 + 1];
static SidSpectrum spectrum;
static float db[Sp::Bands];

static uint8_t bandOf(float hz) { return Sp::bandOf(hz); }

static uint16_t freqOf(float hz) { return (uint16_t)lround(hz * 16777216.0 / Pal); }

// Voice v on `control` at hz, gated with attack 0, decay 0 and the sustain given, its envelope
// settled.
static SidSynth voiceOn(uint8_t v, uint8_t control, float hz, uint8_t sustain = 0xF, uint16_t pw = 0x800)
{
   SidSynth s;
   s.reset(0);
   const uint8_t r = v * 7;
   const uint16_t f = freqOf(hz);
   s.write(r + 0, (uint8_t)f, 0);
   s.write(r + 1, (uint8_t)(f >> 8), 0);
   s.write(r + 2, (uint8_t)pw, 0);
   s.write(r + 3, (uint8_t)(pw >> 8), 0);
   s.write(r + 5, 0x00, 0);
   s.write(r + 6, (uint8_t)(sustain << 4), 0);
   s.write(r + 4, control | SidSynth::Gate, 1);
   s.run(20000);
   return s;
}

// The spectrum of `s` over the next 2,000 samples, with $D418 = mode and the filter given.
static void measure(SidSynth s, uint8_t mode = 0x0F, uint16_t cutoff = 0x7FF, uint8_t routing = 0)
{
   spectrum.reset(s.oscAt, Pal);
   spectrum.write(0x15, cutoff & 7);
   spectrum.write(0x16, (uint8_t)(cutoff >> 3));
   spectrum.write(0x17, routing);
   spectrum.write(0x18, mode);
   spectrum.sampleTo(s, s.oscAt + 2000 * spectrum.cyclesPerSample());
   spectrum.analyze(db);
}

static bool near(float a, float b, float tolerance) { return fabsf(a - b) <= tolerance; }

static void tones()
{
   // Bands: 50 Hz to 8 kHz, about 22 kHz on either clock.
   assert(near(Sp::bandHz(0), 50, 0.01f) && near(Sp::bandHz(Sp::Bands), 8000, 2));
   for (uint8_t b = 0; b < Sp::Bands; b++) assert(Sp::bandOf(Sp::bandHz(b) * 1.01f) == b);
   assert(Sp::bandOf(10) == 0 && Sp::bandOf(20000) == Sp::Bands - 1);
   spectrum.reset(0, Ntsc);
   assert(spectrum.cyclesPerSample() == 46 && near(spectrum.sampleRate(), 22233, 1));
   spectrum.reset(0, Pal);
   assert(spectrum.cyclesPerSample() == Cps && near(spectrum.sampleRate(), 21894, 1));

   // A triangle: its fundamental (8 / pi^2, -1.8 dB) in its band, its third and fifth harmonics
   // 19 and 28 dB down, nothing between them or in the lowest band.
   measure(voiceOn(0, Tri, 1000));
   assert(near(db[bandOf(1000)], -1.8f, 1.5f));
   assert(near(db[bandOf(3000)], -20.9f, 2) && near(db[bandOf(5000)], -29.8f, 2));
   assert(db[bandOf(170)] < -60 && db[bandOf(2000)] < -50 && db[0] < -60);

   // A saw: every harmonic, the second 6 dB under the first (2 / pi, -3.9 dB).
   measure(voiceOn(1, Saw, 500));
   assert(near(db[bandOf(500)], -3.9f, 1.5f) && near(db[bandOf(1000)], -9.9f, 1.5f));
   // A square: odd harmonics only (4 / pi, +2.1 dB, then a third of it).
   measure(voiceOn(1, Pulse, 500));
   assert(near(db[bandOf(500)], 2.1f, 1.5f) && near(db[bandOf(1500)], -7.4f, 2));
   assert(db[bandOf(1000)] < db[bandOf(500)] - 25);

   // The envelope and the volume scale it: sustain 8 is 136 / 255 (-5.5 dB), volume 7 -6.6 dB.
   measure(voiceOn(0, Tri, 1000));
   const float full = db[bandOf(1000)];
   measure(voiceOn(0, Tri, 1000, 8));
   assert(near(db[bandOf(1000)], full - 5.5f, 0.5f));
   measure(voiceOn(0, Tri, 1000), 0x07);
   assert(near(db[bandOf(1000)], full - 6.6f, 0.5f));

   // Volume 0, or no waveform: nothing.
   measure(voiceOn(0, Tri, 1000), 0x00);
   for (float d : db) assert(d < -60);
   measure(voiceOn(0, 0x00, 1000));
   for (float d : db) assert(d < -60);
}

static void filter()
{
   const SidSynth saw = voiceOn(0, Saw, 500);
   measure(saw);
   const float fundamental = db[bandOf(500)], high = db[bandOf(4500)];
   // Low pass at about 500 Hz: the harmonics three octaves up fall by far more than 20 dB.
   measure(saw, 0x1F, 80, 0x01);
   assert(db[bandOf(4500)] < high - 20 && db[bandOf(500)] > fundamental - 6);
   // High pass at about 4 kHz: the fundamental falls instead.
   measure(saw, 0x4F, 700, 0x01);
   assert(db[bandOf(500)] < fundamental - 20 && db[bandOf(4500)] > high - 6);
   // Routed through the filter with no mode chosen: silent, as on the chip.
   measure(saw, 0x0F, 0x7FF, 0x01);
   for (float d : db) assert(d < -60);
   // Resonance raises the band at the cutoff.
   measure(saw, 0x1F, 175, 0x01);
   const float flat = db[bandOf(1000)];
   measure(saw, 0x1F, 175, 0xF1);
   assert(db[bandOf(1000)] > flat + 3);

   // Voice 3 off silences voice 3 unless it goes through the filter.
   const SidSynth three = voiceOn(2, Saw, 500);
   measure(three, 0x8F);
   for (float d : db) assert(d < -60);
   measure(three, 0x9F, 0x7FF, 0x04);
   assert(db[bandOf(500)] > -10);

   // A reset (a new song) leaves the filter and volume at 0, as the host leaves the chip: the
   // routing above is gone, so with only the volume written the voice sounds unfiltered.
   spectrum.reset(three.oscAt, Pal);
   spectrum.write(0x18, 0x0F);
   SidSynth again = three;
   spectrum.sampleTo(again, again.oscAt + 2000 * Cps);
   spectrum.analyze(db);
   assert(db[bandOf(500)] > -10);
   spectrum.reset(three.oscAt, Pal);
   again = three;
   spectrum.sampleTo(again, again.oscAt + 2000 * Cps);
   spectrum.analyze(db);
   for (float d : db) assert(d < -60);   // and no volume until one is written
}

// A volume digi: no voice sounds, and $D418 goes between 15 and 0 at 1 kHz. The mixer's DC
// offset makes it a square: its fundamental, no second harmonic, a third one.
static void digi()
{
   SidSynth s;
   s.reset(0);
   spectrum.reset(0, Pal);
   uint32_t cycle = 0;
   for (unsigned i = 0; i < 200; i++)
   {
      spectrum.sampleTo(s, cycle);
      spectrum.write(0x18, i & 1 ? 0x00 : 0x0F);
      cycle += 493;   // half of 1 kHz
   }
   spectrum.analyze(db);
   assert(near(db[bandOf(1000)], -16, 2));
   assert(db[bandOf(2000)] < db[bandOf(1000)] - 20);
   assert(near(db[bandOf(3000)], -25.5f, 3));
}

// A model that ran on while nothing sampled it: sampling moves up to it, not through the gap,
// and reads silence until a block of samples after the gap is in. So does a reset, or a discard.
static void catchUp()
{
   SidSynth s = voiceOn(0, Tri, 1000);
   spectrum.reset(0, Pal);
   spectrum.write(0x18, 0x0F);
   spectrum.sampleTo(s, s.oscAt + 2000 * Cps);
   s.run(s.oscAt + 50000000);
   spectrum.sampleTo(s, s.oscAt + 1000 * Cps);
   spectrum.analyze(db);
   for (float d : db) assert(d == Sp::FloorDb);
   spectrum.sampleTo(s, s.oscAt + 30 * Cps);
   spectrum.analyze(db);
   assert(near(db[bandOf(1000)], -1.8f, 1.5f));
   spectrum.discard();
   spectrum.analyze(db);
   assert(db[bandOf(1000)] == Sp::FloorDb);
   spectrum.reset(s.oscAt, Pal);
   spectrum.write(0x18, 0x0F);
   spectrum.sampleTo(s, s.oscAt + 1023 * Cps);
   spectrum.analyze(db);
   assert(db[bandOf(1000)] == Sp::FloorDb);
   spectrum.sampleTo(s, s.oscAt + 2 * Cps);
   spectrum.analyze(db);
   assert(near(db[bandOf(1000)], -1.8f, 1.5f));
}

static void bars()
{
   typedef SidBars B;
   B bars;
   bars.reset();
   float levels[Sp::Bands];
   for (float &d : levels) d = B::FloorDb - 10;
   // Rises at once: 0 dB is the top; -15 dB halfway.
   levels[0] = 0;
   levels[1] = -15;
   bars.update(levels);
   assert(bars.level[0] == B::Steps && bars.peak[0] == B::Steps && bars.level[1] == B::Steps / 2 && bars.level[2] == 0);
   // Falls FallSteps a frame; the peak holds HoldFrames, then falls a step a frame.
   levels[0] = B::FloorDb - 10;
   for (unsigned f = 1; f <= B::HoldFrames; f++)
   {
      bars.update(levels);
      assert(bars.level[0] == B::Steps - f * B::FallSteps && bars.peak[0] == B::Steps);
   }
   bars.update(levels);
   assert(bars.peak[0] == B::Steps - 1);
   // A level back above the peak takes it with it.
   levels[0] = 0;
   bars.update(levels);
   assert(bars.level[0] == B::Steps && bars.peak[0] == B::Steps);

   // Cells: a bar 12 steps high fills its bottom row and half the next.
   assert(B::cell(12, 0) == 0xA0 && B::cell(12, 1) == 0x62 && B::cell(12, 2) == 0x20);
   assert(B::cell(1, 0) == 0x64 && B::cell(7, 0) == 0xE3 && B::cell(0, 0) == 0x20);
   assert(B::cell(B::Steps, B::Rows - 1) == 0xA0);

   // The peak's line: bottom for the lowest two eighths of a row, middle for the next four, top
   // for the last two, in any row.
   static const uint8_t Marks[8] = {0x64, 0x64, 0x40, 0x40, 0x40, 0x40, 0x63, 0x63};
   for (uint8_t peak = 1; peak <= B::Steps; peak++) assert(B::peakMark(peak) == Marks[(peak - 1) % 8]);
}

int main()
{
   spectrum.init({samples, re, im, cosine});
   tones();
   filter();
   digi();
   catchUp();
   bars();
   printf("PASS: spectrum\n");
   return 0;
}
