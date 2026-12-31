#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace core::save_list {

// Save/load screen list (G1b1, D409, D411-D413; docs/research/saves_state.md "Slots"). The stock screen has 10 row
// controls and places each save in the row named by its slot (.HDR +0x50), so two saves of one slot hide each other
// and only slots 0-9 exist. Here: rows 0-1 stay fixed (quicksave, autosave by file name), rows 2-9 scroll over every
// other save, newest first; in save mode the first scrolled row is an empty row for a new save. The slot written in
// a .HDR stays the key of that save's minisaves (`minisaves\*.<slot>`, signed char): a new or overwritten save gets
// a slot no other save uses, from kFirstFree..kLastFree (0-1 are the quicksave and autosave).
constexpr int kRows = 10, kFixed = 2, kScrollRows = kRows - kFixed;
constexpr int kFirstFree = 2, kLastFree = 127;
constexpr int kEmpty = -2, kNewSave = -1;  // row_entry results that are not a save index

struct Save {
  std::string name;   // file name without ".hdr", as the row shows it (the screen saves/loads by the row text)
  int slot = -1;      // .HDR +0x50
  uint64_t time = 0;  // .HDR last write (FILETIME), newer = larger
};

inline bool same_name(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i]; ++i) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return i == a.size() && b[i] == 0;
}

struct Layout {
  int fixed[kFixed] = {kEmpty, kEmpty};  // save index shown in rows 0-1
  std::vector<int> scroll;               // save index per scrolled position; kNewSave = the empty new-save row
};

inline Layout layout(const std::vector<Save>& s, bool save_mode) {
  Layout l;
  std::vector<int> rest;
  for (int i = 0; i < static_cast<int>(s.size()); ++i) {
    if (same_name(s[i].name, "quicksave")) l.fixed[0] = i;
    else if (same_name(s[i].name, "autosave")) l.fixed[1] = i;
    else rest.push_back(i);
  }
  std::stable_sort(rest.begin(), rest.end(), [&](int a, int b) {
    if (s[a].time != s[b].time) return s[a].time > s[b].time;
    return s[a].name < s[b].name;
  });
  if (save_mode) l.scroll.push_back(kNewSave);
  l.scroll.insert(l.scroll.end(), rest.begin(), rest.end());
  return l;
}

inline int max_offset(const Layout& l) {
  const int n = static_cast<int>(l.scroll.size()) - kScrollRows;
  return n > 0 ? n : 0;
}
inline int clamp_offset(const Layout& l, int off) { return off < 0 ? 0 : (off > max_offset(l) ? max_offset(l) : off); }

// Scroll bar thumb inside a track `track` pixels long: length in proportion to the rows shown (at least min_len),
// top from 0 (offset 0) to track - len (last offset). len 0 = no bar (every entry fits).
struct Thumb {
  int top = 0, len = 0;
};
inline Thumb thumb(const Layout& l, int off, int track, int min_len) {
  const int m = max_offset(l), total = static_cast<int>(l.scroll.size());
  if (m <= 0 || track <= 0) return {};
  const int len = std::max(std::min(min_len, track), track * kScrollRows / total);
  return {(track - len) * clamp_offset(l, off) / m, len};
}

// What row `row` (0-9) shows at scroll offset `off`: a save index, kNewSave or kEmpty.
inline int row_entry(const Layout& l, int off, int row) {
  if (row < 0 || row >= kRows) return kEmpty;
  if (row < kFixed) return l.fixed[row];
  const size_t k = static_cast<size_t>(clamp_offset(l, off) + row - kFixed);
  return k < l.scroll.size() ? l.scroll[k] : kEmpty;
}

// The row showing the empty new-save entry at offset `off` (save mode), or -1 (scrolled away / load mode).
inline int new_save_row(const Layout& l, int off) {
  for (int row = kFixed; row < kRows; ++row)
    if (row_entry(l, off, row) == kNewSave) return row;
  return -1;
}

// Slot for a save made from the screen. `others` = the saves left on disk (the overwritten one already deleted, as
// the game deletes it before SaveGame); old_slot = the overwritten save's slot or -1. The old slot is kept when it is
// in range and no other save uses it; else the lowest unused slot; -1 when all of kFirstFree..kLastFree are used.
inline int pick_slot(const std::vector<Save>& others, int old_slot) {
  bool used[kLastFree + 1] = {};
  for (const Save& o : others)
    if (o.slot >= 0 && o.slot <= kLastFree) used[o.slot] = true;
  if (old_slot >= kFirstFree && old_slot <= kLastFree && !used[old_slot]) return old_slot;
  for (int k = kFirstFree; k <= kLastFree; ++k)
    if (!used[k]) return k;
  return -1;
}

// A .HDR slot dword as the minisave code uses it (movsx of its low byte): valid 0..127.
inline bool slot_ok(uint32_t v) { return v <= 127; }

}  // namespace core::save_list
