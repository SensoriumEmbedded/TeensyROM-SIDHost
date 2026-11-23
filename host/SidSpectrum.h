// SPDX-License-Identifier: MIT
//
// The spectrum of SID 1's output as it plays, in log-spaced bands, and the bars a text screen
// draws from them.
//
// The samples come from a SidSynth fed with the writes at their cycles, about 22 kHz, so what
// changes inside a frame shows: pulse-width sweeps, sync, several play calls, volume digis.
// The registers at a frame's end miss all of that. A sample is each voice's waveform output
// times its envelope; the filtered voices go through a state-variable filter set from the
// cutoff, resonance and mode, and the sum, plus the mixer's DC offset, is scaled by the volume.
// The filter is an approximation: its cutoff is linear in the register, as on an 8580, and a
// 6581's curve differs from chip to chip.
//
// The rate is what the top band (8 kHz) needs and no more: running the model for each sample is
// most of the cost. A block of Size samples then spans about 46 mS, two frames, and its bins are
// about 21 Hz wide. The bands start at 50 Hz, where each has a bin of its own: the lowest bin
// still takes in everything from about 32 Hz.
//
// analyze() takes the last Size samples, removes their mean, applies a Hann window and an FFT,
// and gives each band the power of its strongest bin, in dB from a full-scale sine. The upper
// bands are many bins wide; a sum over them would hold every band near the loudest, where the
// strongest partial falls toward the treble as music does.
//
// Plain C++17 without libm (whose tables would land in RAM1 on the Teensy): the native tests
// compile it too. The caller owns the buffers.
#pragma once
#include <stdint.h>
#include "SidSynth.h"

// samples, re and im are Size floats each, cosine Size / 2 + 1.
struct SidSpectrumMem { float *samples, *re, *im, *cosine; };

class SidSpectrum
{
public:
   enum : uint16_t { Size = 1024, Bands = 20 };
   static constexpr float LowHz = 50, BandRatio = 1.2888608f;   // 20 bands to 8 kHz
   static constexpr float SampleHz = 22050;                     // about: a whole number of cycles a sample
   static constexpr float FloorDb = -120;                       // what silence reads as

   void init(const SidSpectrumMem &mem);
   // Sampling starts at `cycle`, at clockHz, the real machine's: what the chip sounds at. The
   // filter and volume are 0, as the host leaves the chip between songs.
   void reset(uint32_t cycle, uint32_t clockHz);
   // The samples so far are not analyzed: analyze() reads silence until Size new ones are in, so
   // a block never joins samples from before a gap to the ones after it.
   void discard() { fresh_ = 0; }
   // The writes to SID 1's registers $15-$18, the filter and volume; the rest are the model's.
   void write(uint8_t reg, uint8_t value);
   // Samples up to `cycle`, not at it, running the model to each. A model already past the
   // next sample, as after a time nothing sampled it, moves the sampling up to it and discards.
   void sampleTo(SidSynth &model, uint32_t cycle);
   // Each band's level in dB from the last Size samples: 0 for a full-scale sine in it.
   void analyze(float db[Bands]);

   float sampleRate() const { return rate_; }
   // Band b covers bandHz(b) up to bandHz(b + 1); bandOf(hz) is the band hz falls in, the first
   // or last for one outside them all.
   static float bandHz(uint8_t b);
   static uint8_t bandOf(float hz);
   // The cycles between samples.
   uint8_t cyclesPerSample() const { return cps_; }

private:
   float sample(const SidSynth &model);
   void fft();
   SidSpectrumMem m_{};
   float rate_ = 0;
   uint32_t next_ = 0;
   uint16_t pos_ = 0, fresh_ = 0;   // fresh_: samples since the last gap, up to Size
   uint8_t cps_ = 1;
   uint16_t lo_[Bands]{}, hi_[Bands]{};   // each band's bins
   uint8_t cutoffLo_ = 0, cutoffHi_ = 0, routing_ = 0, mode_ = 0;
   float k_ = 1, a1_ = 0, a2_ = 0, a3_ = 0, ic1_ = 0, ic2_ = 0;   // the filter: damping, gains, state
};

// Bars from band levels: Steps of height, eight to a row as the ROM's bar characters go. A bar
// rises at once and falls FallSteps a frame; its peak holds HoldFrames frames, then falls a
// step a frame. Levels below FloorDb are 0.
struct SidBars
{
   enum : uint8_t { Rows = 10, Steps = Rows * 8, FallSteps = 2, HoldFrames = 25 };
   static constexpr float FloorDb = -30;
   uint8_t level[SidSpectrum::Bands], peak[SidSpectrum::Bands], hold[SidSpectrum::Bands];

   void reset();
   void update(const float db[SidSpectrum::Bands]);
   // The screen code of a bar `level` steps high in its row `row` (0 at the bottom), from the
   // ROM's uppercase set: a space, the seven block heights from an eighth up (the upper ones
   // are reversed top blocks), or a reversed space.
   static uint8_t cell(uint8_t level, uint8_t row);
   // A line at the height of step `peak` in its row: the ROM's lines at the top, middle and
   // bottom of a cell are the ones both character sets share, so it is within a pixel.
   static uint8_t peakMark(uint8_t peak);
};
