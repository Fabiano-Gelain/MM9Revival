// Launcher (F6b) in memory: every row's choices written to a copy of the shipped ini (keys set, every other line and
// comment kept), Custom for values not offered (D484), missing keys read as the game's defaults, the launcher's reading
// of a value = the game's core::ini reading; canvas and sheet font basics.
// launcher_tests <config\mm9revival.ini> <work dir>. Exit 0 = all checks pass.
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/ini.h"
#include "launcher/canvas.h"
#include "launcher/options.h"
#include "launcher/play.h"
#include "launcher/sheet_font.h"

namespace {

int g_fail = 0, g_pass = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    ++g_pass;
  } else {
    ++g_fail;
    std::printf("FAIL %s\n", what.c_str());
  }
}

std::vector<std::string> lines(const std::wstring& path) {
  std::ifstream f(path, std::ios::binary);
  std::vector<std::string> out;
  std::string l;
  while (std::getline(f, l)) {
    if (!l.empty() && l.back() == '\r') l.pop_back();
    out.push_back(l);
  }
  return out;
}

bool is_key_line(const std::string& l, const launcher::Row& row) {
  for (const launcher::Key& k : row.keys) {
    const std::string p = std::string(k.name) + "=";
    if (_strnicmp(l.c_str(), p.c_str(), p.size()) == 0) return true;
  }
  return false;
}

// Lines other than the row's key lines, in order.
std::vector<std::string> others(const std::vector<std::string>& ls, const launcher::Row& row) {
  std::vector<std::string> out;
  for (const std::string& l : ls)
    if (!is_key_line(l, row)) out.push_back(l);
  return out;
}

void put(const std::wstring& path, const char* section, const char* key, const char* value) {
  std::wstring s(section, section + strlen(section)), k(key, key + strlen(key)), v(value, value + strlen(value));
  WritePrivateProfileStringW(s.c_str(), k.c_str(), v.c_str(), path.c_str());
}

const launcher::Row& row(const char* name) {
  for (const launcher::Tab& t : launcher::tabs())
    for (const launcher::Row& r : t.rows)
      if (r.name && strcmp(r.name, name) == 0) return r;
  std::printf("FAIL no row %s\n", name);
  std::exit(1);
}

void test_rows(const std::wstring& shipped, const std::wstring& dir) {
  const std::wstring ini = dir + L"\\rows.ini";
  int rows = 0, choices = 0;
  for (const launcher::Tab& t : launcher::tabs())
    for (const launcher::Row& r : t.rows) {
      if (!r.name) continue;
      ++rows;
      for (size_t c = 0; c < r.choices.size(); ++c) {
        CopyFileW(shipped.c_str(), ini.c_str(), FALSE);
        const std::vector<std::string> before = lines(ini);
        const launcher::Settings s(ini);
        check(s.set(r, static_cast<int>(c)), std::string(r.name) + " set " + r.choices[c].label);
        check(s.current(r) == static_cast<int>(c), std::string(r.name) + " reads back " + r.choices[c].label);
        check(s.label(r) == r.choices[c].label, std::string(r.name) + " label " + r.choices[c].label);
        const std::vector<std::string> after = lines(ini);
        check(others(before, r) == others(after, r), std::string(r.name) + " other lines kept");
        // Each key once, holding the written value.
        for (size_t k = 0; k < r.keys.size(); ++k) {
          int n = 0;
          for (const std::string& l : after)
            if (_strnicmp(l.c_str(), (std::string(r.keys[k].name) + "=").c_str(), strlen(r.keys[k].name) + 1) == 0) ++n;
          check(n >= 1, std::string(r.name) + " key " + r.keys[k].name + " present");
          const std::string& v = r.choices[c].values[k];
          check(s.raw(r.keys[k]) == v.substr(0, v.find('|')), std::string(r.name) + " key " + r.keys[k].name + " value");
        }
        ++choices;
      }
    }
  std::printf("rows %d, choices %d written and read back\n", rows, choices);
  DeleteFileW(ini.c_str());
}

void test_custom_and_defaults(const std::wstring& dir) {
  const std::wstring ini = dir + L"\\custom.ini";
  DeleteFileW(ini.c_str());
  const launcher::Settings s(ini);
  // Missing file / keys: the game's defaults.
  const struct { const char* row; const char* label; } kDefaults[] = {
      {"Display Mode", "Borderless"}, {"Aspect Ratio", "Widescreen"}, {"Anti-Aliasing", "MSAA 4x"},
      {"Frame Rate Limit", "Auto"},   {"V-Sync", "On"},               {"Field of View", "110%"},
      {"Texture Filtering", "Anisotropic 16x"}, {"UI Filtering", "Bicubic"}, {"HUD Layout", "Widescreen"},
      {"Menu Side Art", "On"},        {"Shadows", "Enhanced"},        {"Lighting", "Enhanced"},
      {"Water", launcher::kCustomLabel},  // WaterOpaque 1 alone still draws fountains late (D356)
      {"Skip Intro Videos", "Off"},   {"Map Zoom and Pan", "On"},
      {"Map Fog of War", "On"},       {"Right-Click Identify on Loot", "On"},
      {"Center Cursor After Mouselook", "On"}};
  for (const auto& d : kDefaults) check(s.label(row(d.row)) == d.label, std::string("default ") + d.row);
  // Aliases and spellings the game accepts.
  put(ini, "Render", "UiFilter", "filtered");
  check(s.label(row("UI Filtering")) == "Bilinear", "UiFilter=filtered -> Bilinear");
  put(ini, "Render", "VSync", "1");
  check(s.label(row("V-Sync")) == "On", "VSync=1 -> On");
  put(ini, "Render", "FovScale", "1.20");
  check(s.label(row("Field of View")) == "120%", "FovScale=1.20 -> 120%");
  put(ini, "Render", "MSAA", "1");
  check(s.label(row("Anti-Aliasing")) == "Off", "MSAA=1 -> Off");
  put(ini, "Game", "SkipIntro", "on");
  check(s.label(row("Skip Intro Videos")) == "On", "SkipIntro=on -> On");
  // Values not offered: Custom (D484), and a step leaves it.
  put(ini, "Render", "MSAA", "3");
  check(s.current(row("Anti-Aliasing")) == -1 && s.label(row("Anti-Aliasing")) == launcher::kCustomLabel, "MSAA=3 -> Custom");
  check(s.step(row("Anti-Aliasing"), +1) && s.label(row("Anti-Aliasing")) == "Off", "Custom +1 -> first");
  put(ini, "Render", "MSAA", "3");
  check(s.step(row("Anti-Aliasing"), -1) && s.label(row("Anti-Aliasing")) == "MSAA 8x", "Custom -1 -> last");
  put(ini, "Render", "PropShadows", "0");
  check(s.label(row("Shadows")) == launcher::kCustomLabel, "mixed shadow keys -> Custom");
  check(s.step(row("Shadows"), +1) && s.label(row("Shadows")) == "Default", "mixed +1 -> Default");
  check(s.step(row("Shadows"), +1) && s.label(row("Shadows")) == "Enhanced", "Default +1 -> Enhanced (wraps)");
  put(ini, "Timing", "MaxFps", "57");
  check(s.label(row("Frame Rate Limit")) == launcher::kCustomLabel, "MaxFps=57 -> Custom");
  put(ini, "Render", "Widescreen", "21:9");
  check(s.label(row("Aspect Ratio")) == launcher::kCustomLabel, "Widescreen=21:9 -> Custom");
  DeleteFileW(ini.c_str());
}

// The shipped ini: every row on an offered value, effects Enhanced (D476).
void test_shipped(const std::wstring& shipped) {
  const launcher::Settings s(shipped);
  for (const launcher::Tab& t : launcher::tabs())
    for (const launcher::Row& r : t.rows)
      if (r.name) check(s.current(r) >= 0, std::string("shipped ini: ") + r.name + " not Custom");
  for (const char* e : {"Shadows", "Lighting", "Water"})
    check(s.label(row(e)) == "Enhanced", std::string("shipped ini: ") + e + " Enhanced");
}

// The launcher reads integer and boolean keys as core::ini does (what the game sees).
void test_game_reading(const std::wstring& dir) {
  const std::wstring ini = dir + L"\\parity.ini";
  DeleteFileW(ini.c_str());
  core::ini::set_path(ini.c_str());
  const char* kStored[] = {"", "0", "1", "2", "4", "8", "24", "on", "off", "true", "False", "0x4", "abc", "4.0", " 1 "};
  int n = 0;
  for (const char* stored : kStored)
    for (const char* offered : {"0", "1", "4", "24", "on", "off"}) {
      const launcher::Key ik{"T", "I", launcher::Kind::integer, "4"};
      const launcher::Key bk{"T", "B", launcher::Kind::boolean, "1"};
      put(ini, "T", "I", stored);
      put(ini, "T", "B", stored);
      const int gi = core::ini::get_int("T", "I", 4);
      const bool gb = core::ini::get_bool("T", "B", true);
      put(ini, "T", "I", offered);
      put(ini, "T", "B", offered);
      const int oi = core::ini::get_int("T", "I", 4);
      const bool ob = core::ini::get_bool("T", "B", true);
      put(ini, "T", "I", stored);
      put(ini, "T", "B", stored);
      const launcher::Settings s(ini);
      check(launcher::same_value(ik, s.raw(ik), offered) == (gi == oi), std::string("int '") + stored + "' vs " + offered);
      check(launcher::same_value(bk, s.raw(bk), offered) == (gb == ob), std::string("bool '") + stored + "' vs " + offered);
      n += 2;
    }
  std::printf("game reading: %d comparisons\n", n);
  DeleteFileW(ini.c_str());
}

void test_canvas() {
  using namespace launcher;
  Image a(4, 4, {200, 100, 50, 255});
  Image same = resize(a, 4, 4);
  check(same.at(1, 1).r == 200 && same.at(1, 1).a == 255, "resize same size keeps a flat image");
  Image up = resize(a, 9, 7);
  check(up.w == 9 && up.h == 7 && up.at(4, 3).g == 100, "resize up keeps a flat color");
  Image dst(2, 1, {0, 0, 0, 255});
  over(dst, Image(1, 1, {255, 255, 255, 127.5f}), 1, 0);
  check(dst.at(0, 0).r == 0 && std::abs(dst.at(1, 0).r - 127.5f) < 0.01f && dst.at(1, 0).a == 255, "over half white on black");
  // Sheet: glyph ink in columns 1-2 and 4, an all-opaque separator at 6.
  Image sheet(8, 3);
  for (int y = 0; y < 3; ++y) sheet.at(6, y).a = 255;
  sheet.at(1, 0).a = sheet.at(2, 1).a = sheet.at(4, 2).a = 255;
  SheetFont f(sheet, SheetFont::ascii_map(), 5);
  check(f.glyphs() == 2 && f.run(0) == std::make_pair(1, 3) && f.run(1) == std::make_pair(4, 5), "sheet runs");
  check(f.advance('!') == 3 && f.advance('"') == 2 && f.advance(' ') == 5 && f.width("! \"") == 10, "advances");
  check(f.width("!!", 1.5f) == 9, "scaled width");
}

// Play through Galaxy (D597) with copies of this program as the client and the game: the client gets Galaxy's own command
// line, starts the game later from another process, and the game is found by its folder. See wmain for their parts.
void test_play(const std::wstring& dir) {
  wchar_t self[MAX_PATH] = {}, full[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  GetFullPathNameW(dir.c_str(), MAX_PATH, full, nullptr);
  const std::wstring game = std::wstring(full) + L"\\play game", other = std::wstring(full) + L"\\other game";
  const std::wstring client = std::wstring(full) + L"\\GalaxyClient.exe";
  for (const std::wstring& d : {game, other}) {
    CreateDirectoryW(d.c_str(), nullptr);
    CreateDirectoryW((d + L"\\mm9revival").c_str(), nullptr);
    CopyFileW(self, (d + L"\\lithtech.exe").c_str(), FALSE);
  }
  CopyFileW(self, client.c_str(), FALSE);
  check(play::galaxy_client(game).empty(), "a folder Galaxy did not install starts directly");
  check(play::galaxy_command(L"C:\\G\\GalaxyClient.exe", L"C:\\a b") ==
            L"\"C:\\G\\GalaxyClient.exe\" /command=runGame /gameId=1207658978 /path=\"C:\\a b\"", "Galaxy command line");
  auto wait = [&](bool up) {
    for (int i = 0; i < 100 && (play::running(game) != 0) != up; ++i) Sleep(50);
    return (play::running(game) != 0) == up;
  };
  HANDLE p = nullptr;
  check(!play::running(game), "no game at first");
  check(play::start(game, client, &p) && !p, "client started");
  check(wait(true), "game started by the client is found");
  check(!play::running(other), "a game in another folder is not taken for ours");
  check(wait(false), "its end is seen");
  check(play::start(game, L"", &p) && p, "direct start");
  check(p && GetProcessId(p) == (wait(true) ? play::running(game) : 0), "direct start: the same process is found");
  if (p) WaitForSingleObject(p, 5000), CloseHandle(p);
  check(!play::start(L"C:\\no such folder", L"", &p) && !p, "a missing game is reported");
}

DWORD WINAPI idle(void*) { return Sleep(1500), 0; }

}  // namespace

int wmain(int argc, wchar_t** argv) {
  const std::wstring me = argv[0];
  if (me.find(L"lithtech.exe") != std::wstring::npos) return CloseHandle(CreateThread(nullptr, 0, idle, nullptr, 0, nullptr)), Sleep(1500), 0;
  if (me.find(L"GalaxyClient.exe") != std::wstring::npos) {
    if (argc != 4 || wcscmp(argv[1], L"/command=runGame") || wcscmp(argv[2], L"/gameId=1207658978") || wcsncmp(argv[3], L"/path=", 6)) return 1;
    Sleep(300);
    HANDLE p = nullptr;
    return play::start(argv[3] + 6, L"", &p) ? 0 : 1;
  }
  if (argc < 3) return std::printf("usage: launcher_tests <mm9revival.ini> <work dir>\n"), 2;
  CreateDirectoryW(argv[2], nullptr);
  test_canvas();
  test_shipped(argv[1]);
  test_rows(argv[1], argv[2]);
  test_custom_and_defaults(argv[2]);
  test_game_reading(argv[2]);
  test_play(argv[2]);
  std::printf("launcher_tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
