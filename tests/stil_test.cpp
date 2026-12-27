// SPDX-License-Identifier: MIT
// STIL (host/SidStil.h): a tune's entry and its folder's found in a file in STIL's format however it
// is cut into chunks, the search ending past the folder; the song's rows at 40 columns; the HVSC path.
// Build: c++ -std=gnu++17 -I host tests/stil_test.cpp host/SidStil.cpp host/SidCanvas.cpp
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "SidStil.h"

static std::string crlf(const std::string &s)
{
   std::string out;
   for (char c : s) { if (c == '\n') out += '\r'; out += c; }
   return out;
}

static const std::string Stil =
   "#############\n"
   "#  STIL v81\n"
   "#############\n"
   "\n"
   "### /DEMOS/ ####\n"
   "\n"
   "/DEMOS/A/First.sid\n"
   "COMMENT: The first entry.\n"
   "\n"
   "### /MUSICIANS/H/Hubbard_Rob ####\n"
   "\n"
   "/MUSICIANS/H/Hubbard_Rob/\n"
   "COMMENT: Rob's own comments are marked (RH).\n"
   "\n"
   "/MUSICIANS/H/Hubbard_Rob/Commando.sid\n"
   "COMMENT: File-wide words.\n"
   "(#1)\n"
   "  TITLE: Main theme (0:00-1:23)\n"
   " ARTIST: Rob Hubbard\n"
   "COMMENT: A comment that runs\n"
   "         over two lines.\n"
   "  TITLE: Second cover (1:23)\n"
   "(#3)\n"
   "   NAME: High score\n"
   " AUTHOR: R. Hubbard\n"
   "\n"
   "/MUSICIANS/H/Hubbard_Rob/Commando2.sid\n"
   "COMMENT: Not Commando.\n"
   "\n"
   "/MUSICIANS/H/Hubbard_Rob/Sub/Inner.sid\n"
   "COMMENT: In a subfolder.\n"
   "\n"
   "/MUSICIANS/H/Hubbard_Rob/Later.sid\n"
   "COMMENT: Past the folder's group, never read.\n"
   "\n"
   "/MUSICIANS/Z/Last.sid\n"
   "COMMENT: The last entry.";

struct Found { bool done; SidStilEntry tune, folder; std::string tuneText, folderText; uint16_t used; };

static Found find(const std::string &file, const char *path, size_t chunk = 0, bool grouped = true, uint16_t cap = 4096)
{
   static char buf[8192];
   SidStilFinder f;
   f.begin(path, buf, 10, cap, grouped);
   bool done = false;
   if (!chunk) chunk = file.size();
   for (size_t at = 0; at < file.size() && !done; at += chunk)
      done = f.feed(file.data() + at, file.size() - at < chunk ? file.size() - at : chunk);
   Found r{done, f.tune(), f.folder(), "", "", f.used()};
   if (r.tune.found) r.tuneText.assign(buf + r.tune.at, r.tune.len);
   if (r.folder.found) r.folderText.assign(buf + r.folder.at, r.folder.len);
   return r;
}

static std::vector<SidStilRow> rows(const SidStilText &t, uint16_t song)
{
   const uint16_t n = sidStilRows(t, song, 0, 0, nullptr);
   std::vector<SidStilRow> out(n);
   assert(sidStilRows(t, song, 0, n, out.data()) == n);
   return out;
}

static std::string joined(const std::vector<SidStilRow> &r)
{
   std::string s;
   for (const SidStilRow &row : r) s += std::string(row.text) + "|" + (char)('0' + row.kind) + "\n";
   return s;
}

// One entry of its own, as the finder would leave it, for the rows' tests.
static SidStilText one(const std::string &entry, std::string &store)
{
   store = entry;
   SidStilText t{};
   t.buf = store.data();
   t.tune = SidStilEntry{0, (uint16_t)store.size(), true, false};
   return t;
}

int main()
{
   const std::string commando =
      "COMMENT: File-wide words.\n(#1)\n  TITLE: Main theme (0:00-1:23)\n ARTIST: Rob Hubbard\n"
      "COMMENT: A comment that runs\n         over two lines.\n  TITLE: Second cover (1:23)\n(#3)\n"
      "   NAME: High score\n AUTHOR: R. Hubbard\n\n";
   const std::string folder = "COMMENT: Rob's own comments are marked (RH).\n\n";

   // The tune's entry and its folder's, whatever the chunks, in LF and CRLF.
   for (int ends = 0; ends < 2; ends++)
   {
      const std::string file = ends ? crlf(Stil) : Stil;
      const size_t stop = file.find("/MUSICIANS/H/Hubbard_Rob/Sub/");
      for (size_t chunk : {(size_t)0, (size_t)1, (size_t)2, (size_t)3, (size_t)7, (size_t)64, (size_t)100, (size_t)4096})
      {
         const Found r = find(file, "/MUSICIANS/H/Hubbard_Rob/Commando.sid", chunk);
         assert(r.done && r.tune.found && r.folder.found && !r.tune.cut);
         assert(r.tuneText == (ends ? crlf(commando) : commando));
         assert(r.folderText == (ends ? crlf(folder) : folder));
         assert(r.folder.at == 10 && r.tune.at == 10 + r.folder.len && r.used == r.tune.at + r.tune.len);
      }
      // With both found, done at the next path line. A tune with no entry: done at the end of the
      // first path line past its folder's group (the subfolder's), and not before.
      const size_t next = file.find("/MUSICIANS/H/Hubbard_Rob/Commando2.sid");
      assert(find(file.substr(0, next + 1), "/MUSICIANS/H/Hubbard_Rob/Commando.sid").done);
      assert(!find(file.substr(0, next), "/MUSICIANS/H/Hubbard_Rob/Commando.sid").done);
      const size_t eol = file.find('\n', stop);
      assert(find(file.substr(0, eol + 1), "/MUSICIANS/H/Hubbard_Rob/Missing.sid").done);
      assert(!find(file.substr(0, eol), "/MUSICIANS/H/Hubbard_Rob/Missing.sid").done);
   }
   // Case does not matter; a longer name or a prefix is another tune.
   assert(find(Stil, "/musicians/h/HUBBARD_ROB/commando.SID").tuneText == commando);
   assert(find(Stil, "/MUSICIANS/H/Hubbard_Rob/Commando2.sid").tuneText == "COMMENT: Not Commando.\n\n");
   assert(!find(Stil, "/MUSICIANS/H/Hubbard_Rob/Command.sid").tune.found);
   // Trailing spaces on a path line are not part of it.
   {
      std::string spaced = Stil;
      spaced.replace(spaced.find("Commando.sid\n"), 13, "Commando.sid  \n");
      assert(find(spaced, "/MUSICIANS/H/Hubbard_Rob/Commando.sid").tuneText == commando);
      // A space inside one is.
      assert(!find("/A/Comm ando.sid\nCOMMENT: x\n", "/A/Commando.sid").tune.found);
   }
   // The first entry, and the last, which has no line end; past its folder only the end of the file.
   {
      const Found first = find(Stil, "/DEMOS/A/First.sid", 5);
      assert(first.tuneText == "COMMENT: The first entry.\n\n" && !first.folder.found && first.done);
      const Found last = find(Stil, "/MUSICIANS/Z/Last.sid", 3);
      assert(last.tuneText == "COMMENT: The last entry." && !last.done);
   }
   // A missing tune in a folder with entries: its folder's entry, and done past the folder.
   {
      const Found r = find(Stil, "/MUSICIANS/H/Hubbard_Rob/Missing.sid", 11);
      assert(!r.tune.found && r.folder.found && r.folderText == folder && r.done);
      const Found none = find(Stil, "/GAMES/Q/Nothing.sid");
      assert(!none.tune.found && !none.folder.found && !none.done && none.used == 10);
   }
   // A subfolder's tune: its own folder only, not the one above.
   {
      const Found r = find(Stil, "/MUSICIANS/H/Hubbard_Rob/Sub/Inner.sid", 9);
      assert(r.tuneText == "COMMENT: In a subfolder.\n\n" && !r.folder.found);
   }
   // Not grouped (BUGlist.txt): an entry after the folder's group is still found.
   {
      assert(!find(Stil, "/MUSICIANS/H/Hubbard_Rob/Later.sid").tune.found);
      assert(find(Stil, "/MUSICIANS/H/Hubbard_Rob/Later.sid", 0, false).tuneText ==
             "COMMENT: Past the folder's group, never read.\n\n");
   }
   // A full buffer cuts the entry, and the next lines are not copied either.
   {
      const Found r = find(Stil, "/MUSICIANS/H/Hubbard_Rob/Commando.sid", 7, true, 10 + 60);
      assert(r.folder.found && !r.folder.cut && r.tune.found && r.tune.cut);
      assert(r.tuneText == commando.substr(0, 60 - folder.size()) && r.used == 70);
   }

   // The rows. Song 1: its block, then the file's comment, then the folder's, a blank row between.
   static char buf[8192];
   SidStilFinder f;
   f.begin("/MUSICIANS/H/Hubbard_Rob/Commando.sid", buf, 0, sizeof buf, true);
   f.feed(Stil.data(), Stil.size());
   SidStilText t{buf, f.tune(), f.folder(), SidStilEntry{}};
   assert(joined(rows(t, 1)) ==
          "TITLE: Main theme (0:00-1:23)|0\n"
          "ARTIST: Rob Hubbard|0\n"
          "A comment that runs over two lines.|0\n"
          "TITLE: Second cover (1:23)|0\n"
          "|1\n"
          "File-wide words.|1\n"
          "|2\n"
          "Rob's own comments are marked (RH).|2\n");
   // Song 2 has no block: the file's and the folder's comments only. Song 3: NAME and AUTHOR.
   assert(joined(rows(t, 2)) == "File-wide words.|1\n|2\nRob's own comments are marked (RH).|2\n");
   assert(rows(t, 3)[0].text == std::string("NAME: High score") && rows(t, 3)[1].text == std::string("AUTHOR: R. Hubbard"));
   // CRLF gives the same rows.
   {
      const std::string c = crlf(Stil);
      SidStilFinder g;
      static char buf2[8192];
      g.begin("/MUSICIANS/H/Hubbard_Rob/Commando.sid", buf2, 0, sizeof buf2, true);
      g.feed(c.data(), c.size());
      assert(joined(rows(SidStilText{buf2, g.tune(), g.folder(), SidStilEntry{}}, 1)) == joined(rows(t, 1)));
   }
   // A window of rows is the same rows.
   {
      const std::vector<SidStilRow> all = rows(t, 1);
      SidStilRow page[3];
      assert(sidStilRows(t, 1, 2, 3, page) == all.size());
      for (int i = 0; i < 3; i++) assert(!strcmp(page[i].text, all[2 + i].text) && page[i].kind == all[2 + i].kind);
   }
   // No song blocks: the whole entry, for every song.
   {
      std::string s;
      const SidStilText e = one("  TITLE: Cover\n ARTIST: Someone\n", s);
      assert(joined(rows(e, 1)) == "TITLE: Cover|0\nARTIST: Someone|0\n" && joined(rows(e, 7)) == joined(rows(e, 1)));
   }
   // The BUGlist entry last: BUG labeled, a line that is no field continues the one before it.
   {
      std::string s = "COMMENT: Tune text.\n";
      const size_t bugAt = s.size();
      s += "    BUG: Plays garbage at\n         0:32. \n(iAN CooG)\n";
      SidStilText e{};
      e.buf = s.data();
      e.tune = SidStilEntry{0, (uint16_t)bugAt, true, false};
      e.bug = SidStilEntry{(uint16_t)bugAt, (uint16_t)(s.size() - bugAt), true, false};
      assert(joined(rows(e, 1)) == "Tune text.|0\n|3\nBUG: Plays garbage at 0:32. (iAN CooG)|3\n");
   }
   // A field with only a colon in column 7 counts; text before a field is a field of its own.
   {
      std::string s;
      assert(joined(rows(one("Loose words\n  TITLE:Close\nTITLE: Not a field\n", s), 1)) ==
             "Loose words|0\nTITLE: Close TITLE: Not a field|0\n");
      // A name must fill the seven columns before the colon, and the colon must be there.
      assert(joined(rows(one("COMMENT: a\n NAME  : b\nCOMMENTARY c\n", s), 1)) == "a NAME : b COMMENTARY c|0\n");
   }
   // Wrapping: exactly 40 fits, 41 wraps at the space, a word longer than a row is broken.
   {
      std::string s;
      const std::string a19(19, 'a'), a20(20, 'a'), a21(21, 'a'), w40(40, 'b');
      assert(joined(rows(one("COMMENT: " + a19 + " " + a20 + "\n", s), 1)) == a19 + " " + a20 + "|0\n");
      assert(joined(rows(one("COMMENT: " + a19 + " " + a21 + "\n", s), 1)) == a19 + "|0\n" + a21 + "|0\n");
      assert(joined(rows(one("COMMENT: " + w40 + "\n", s), 1)) == w40 + "|0\n");
      assert(joined(rows(one("COMMENT: " + w40 + "cc dd\n", s), 1)) == w40 + "|0\ncc dd|0\n");
      // A label wraps with its words.
      assert(joined(rows(one("  TITLE: " + w40 + "\n", s), 1)) == "TITLE:|0\n" + w40 + "|0\n");
   }
   // Accented letters take the cells the screen gives them: AE is two.
   {
      std::string s;
      const std::string w38(38, 'a');
      assert(joined(rows(one("COMMENT: " + w38 + "\xC9\n", s), 1)) == w38 + "E|0\n");
      assert(joined(rows(one("COMMENT: " + w38 + "\xC6\xC6\n", s), 1)) == w38 + "AE|0\nAE|0\n");
      assert(joined(rows(one("COMMENT: " + w38 + " \xC6\n", s), 1)) == w38 + "|0\nAE|0\n");
      assert(joined(rows(one("COMMENT: Tr\xE6sk\n", s), 1)) == "TrAEsk|0\n");
   }
   // A cut entry ends with a note.
   {
      std::string s;
      SidStilText e = one("COMMENT: Some words\n", s);
      e.tune.cut = true;
      assert(joined(rows(e, 1)) == "Some words|0\n(the rest is too long to show)|4\n");
   }
   // Nothing found: no rows.
   assert(sidStilRows(SidStilText{buf, SidStilEntry{}, SidStilEntry{}, SidStilEntry{}}, 1, 0, 0, nullptr) == 0);

   // The path: Songlengths.md5's first, then below the root, then from the top folders.
   {
      SidStilSource src;
      assert(!strcmp(sidStilPath("/MUSICIANS/A/b.sid", "/x/y.sid", "/HVSC", src), "/MUSICIANS/A/b.sid") && src == StilFromLengths);
      assert(!strcmp(sidStilPath("", "/HVSC/C64Music/DEMOS/x.sid", "/hvsc/c64music", src), "/DEMOS/x.sid") && src == StilBelowRoot);
      assert(!strcmp(sidStilPath(nullptr, "/MUSICIANS/A/b.sid", "", src), "/MUSICIANS/A/b.sid") && src == StilBelowRoot);
      assert(!strcmp(sidStilPath("", "/HVSCX/DEMOS/x.sid", "/HVSC", src), "/DEMOS/x.sid") && src == StilFromFolders);
      assert(!strcmp(sidStilPath("", "/Games/Musicians/T/t.sid", nullptr, src), "/Musicians/T/t.sid") && src == StilFromFolders);
      assert(!sidStilPath("", "/Music/t.sid", nullptr, src) && src == StilNoPath);
   }
   puts("PASS: stil");
   return 0;
}
