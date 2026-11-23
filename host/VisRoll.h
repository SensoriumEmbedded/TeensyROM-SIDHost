// SPDX-License-Identifier: MIT
//
// The piano roll: pitch across, C1 to G7 at two semitones a cell (a half block each), and
// time running up the screen, the newest step at the bottom. A held note is a column that
// does not move as the rows scroll, so the canvas sends only where notes change. Voices
// playing noise are drawn dark grey: their "note" is the noise rate. A muted voice's notes are
// grey, as it was when they played. Below the roll, each voice's
// note by name. ROM characters only; it draws in the view rows (ViewFirstRow to ViewLastRow).
#pragma once
#include "SidCanvas.h"
#include "SidNotes.h"
#include "SidState.h"
#include "VisColors.h"

namespace VisRoll
{
   enum : uint8_t { Ruler = 8, Top = 9, Rows = 9, Names = 18 };
   enum : uint8_t { StepFrames = 3 };               // frames to a row: 9 rows show about half a second
   enum : uint8_t { Low = 24, High = 103 };         // C1 and G7, MIDI numbering
   enum : uint8_t { None, Tone, Noise, Muted };   // Muted: a tone the chip did not sound
   enum : uint8_t { LeftHalf = 0x61, RightHalf = 0xE1, Less = 0x3C, More = 0x3E };   // screen codes

   struct Mark { uint8_t note, kind; };
   static Mark History[Rows][3];   // a ring: Newest is the latest step
   static Mark Pending[3];         // the step being gathered: each voice's last gated note in it
   static uint8_t Newest;
   static uint32_t LastStep, LastFrames;
   static SidNotes Notes;

   // The real machine's SID clock, which sets the pitch each register value sounds.
   static FLASHMEM void setClock(uint32_t clockHz) { Notes.build(clockHz); }

   static FLASHMEM Mark markOf(const SidState &s, uint8_t v)
   {
      if (!s.gate(v)) return Mark{0, None};
      const uint8_t kind = s.control(v) & SidState::Noise ? Noise : (s.muted >> v) & 1 ? Muted : Tone;
      return Mark{Notes.note(s.freq(v)), kind};
   }

   static FLASHMEM void clear(uint32_t frames)
   {
      for (uint8_t r = 0; r < Rows; r++)
         for (uint8_t v = 0; v < 3; v++) History[r][v] = Mark{0, None};
      for (uint8_t v = 0; v < 3; v++) Pending[v] = Mark{0, None};
      Newest = 0;
      LastStep = LastFrames = frames;
   }

   static FLASHMEM void drawRow(SidCanvas &c, uint8_t row, const Mark *marks)
   {
      c.line(row, "", 1);
      for (uint8_t v = 0; v < 3; v++)
      {
         const Mark m = marks[v];
         if (m.kind == None) continue;
         const uint8_t color = m.kind == Tone ? VisColors::Voice[v] : m.kind == Muted ? VisColors::MutedDrawn : 11;
         // Out of range: a marker at the edge, where no note in range is drawn already.
         if (m.note < Low || m.note > High)
         {
            const uint8_t col = m.note < Low ? 0 : SidCanvas::Cols - 1;
            if (c.codeAt(col, row) == SidCanvas::Space) c.put(col, row, m.note < Low ? Less : More, color);
            continue;
         }
         const uint8_t col = (uint8_t)((m.note - Low) / 2);
         uint8_t code = (m.note - Low) & 1 ? RightHalf : LeftHalf;
         const uint8_t there = c.codeAt(col, row);
         if (there == SidCanvas::Solid || ((there == LeftHalf || there == RightHalf) && there != code)) code = SidCanvas::Solid;
         c.put(col, row, code, color);
      }
   }

   static FLASHMEM void enter(SidCanvas &c)
   {
      c.line(Ruler, "", 12);
      for (uint8_t octave = 1; octave <= 7; octave++)
      {
         const char label[3] = {'C', (char)('0' + octave), 0};
         c.text((uint8_t)((octave - 1) * 6), Ruler, label, 12);
      }
      clear(LastFrames);
   }

   static FLASHMEM void frame(const SidState &s, SidCanvas &c)
   {
      if (s.frames < LastFrames) clear(s.frames);   // a new song: the frame count started over
      LastFrames = s.frames;
      for (uint8_t v = 0; v < 3; v++)
      {
         const Mark m = markOf(s, v);
         if (m.kind != None) Pending[v] = m;
      }
      if (s.frames - LastStep >= StepFrames)
      {
         LastStep = s.frames;
         Newest = (uint8_t)((Newest + 1) % Rows);
         for (uint8_t v = 0; v < 3; v++)
         {
            History[Newest][v] = Pending[v];
            Pending[v] = markOf(s, v);   // a note still held carries into the next step
         }
         for (uint8_t i = 0; i < Rows; i++) drawRow(c, Top + i, History[(Newest + 1 + i) % Rows]);
      }
      char line[41];
      for (uint8_t v = 0; v < 3; v++)
      {
         const Mark m = markOf(s, v);
         char name[4] = "---";
         if (s.freq(v)) SidNotes::name(Notes.note(s.freq(v)), name);
         snprintf(line, sizeof line, "V%u", (unsigned)(v + 1));
         c.text((uint8_t)(v * 13), Names, line, VisColors::name(v, s.muted), 3);
         c.text((uint8_t)(v * 13 + 3), Names, m.kind == Noise ? "noise" : name, m.kind == Tone ? 1 : m.kind == Muted ? VisColors::MutedDrawn : 11, 9);
      }
   }
}
