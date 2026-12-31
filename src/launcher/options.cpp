#include "launcher/options.h"

#include <windows.h>

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace launcher {

namespace {

const Key kDisplay{"Render", "Display", Kind::text, "borderless"};
const Key kWidescreen{"Render", "Widescreen", Kind::text, "auto"};
const Key kMsaa{"Render", "MSAA", Kind::integer, "4"};
const Key kMaxFps{"Timing", "MaxFps", Kind::text, "auto"};
const Key kVSync{"Render", "VSync", Kind::boolean, "1"};
const Key kFov{"Render", "FovScale", Kind::number, "1.1"};
const Key kTexFilter{"Render", "TextureFilter", Kind::text, "filtered"};
const Key kUiFilter{"Render", "UiFilter", Kind::text, "bicubic"};
const Key kHudEdges{"Render", "HudEdges", Kind::integer, "1"};
const Key kSideArt{"Render", "SideArt", Kind::integer, "1"};

Row on_off(const char* name, Key key) {
  return {name, {key}, {{"On", {"1"}}, {"Off", {"0"}}}};
}

// Default (as the game) / Enhanced for a group of integer keys (D475, D487).
Row group(const char* name, std::vector<Key> keys, std::vector<std::string> stock, std::vector<std::string> ours) {
  return {name, std::move(keys), {{"Default", std::move(stock)}, {"Enhanced", std::move(ours)}}};
}

Key ikey(const char* name, const char* def) { return {"Render", name, Kind::integer, def}; }
Key bkey(const char* section, const char* name, const char* def) { return {section, name, Kind::boolean, def}; }

std::vector<Tab> build() {
  Row fps{"Frame Rate Limit", {kMaxFps}, {{"Auto", {"auto"}}}};
  for (const char* n : {"30", "60", "75", "90", "100", "120", "144", "165", "180", "200"}) {
    fps.choices.push_back({std::string(n) + " FPS", {n}});
  }
  fps.choices.push_back({"Unlimited", {"0"}});

  Row fov{"Field of View", {kFov}, {}};
  for (const char* v : {"1.0", "1.05", "1.1", "1.15", "1.2", "1.25", "1.3"}) {
    fov.choices.push_back({std::to_string(static_cast<int>(std::lround(std::atof(v) * 100))) + "%", {v}});
  }

  Tab graphics{"Graphics",
               {
                   {"Display Mode", {kDisplay}, {{"Borderless", {"borderless"}}, {"Fullscreen", {"exclusive"}}}},
                   {"Aspect Ratio", {kWidescreen}, {{"Widescreen", {"auto"}}, {"4:3", {"off"}}}},
                   {"Anti-Aliasing",
                    {kMsaa},
                    {{"Off", {"0|1"}}, {"MSAA 2x", {"2"}}, {"MSAA 4x", {"4"}}, {"MSAA 8x", {"8"}}}},
                   fps,
                   {"V-Sync", {kVSync}, {{"On", {"on"}}, {"Off", {"off"}}}},
                   fov,
                   {},
                   {"Texture Filtering", {kTexFilter}, {{"Anisotropic 16x", {"filtered"}}, {"Point", {"point"}}}},
                   {"UI Filtering",
                    {kUiFilter},
                    {{"Bicubic", {"bicubic"}}, {"Bilinear", {"bilinear|filtered"}}, {"Point", {"point"}}}},
                   {"HUD Layout", {kHudEdges}, {{"Widescreen", {"1"}}, {"Classic", {"0"}}}},
                   on_off("Menu Side Art", kSideArt),
               }};
  Tab effects{"Effects",
              {
                  group("Shadows",
                        {ikey("Shadows", "1"), ikey("PropShadows", "1"), ikey("FarShadows", "1"),
                         ikey("LampShadows", "1")},
                        {"0", "0", "0", "0"}, {"1", "1", "1", "1"}),
                  group("Lighting",
                        {ikey("CharLight", "1"), ikey("LampPixel", "1"), ikey("LampMode", "1"),
                         ikey("DarkModels", "1")},
                        {"0", "0", "0", "0"}, {"1", "1", "1", "1"}),
                  group("Water",
                        {ikey("WaterMirror", "0"), ikey("WaterWaves", "0"), ikey("WaterRain", "0"),
                         ikey("WaterClear", "0"), ikey("WaterOpaque", "1"), ikey("WaterShore", "0")},
                        {"0", "0", "0", "0", "0", "0"}, {"1", "1", "1", "1", "1", "24"}),
              }};
  Tab gameplay{"Gameplay",
               {
                   on_off("Skip Intro Videos", bkey("Game", "SkipIntro", "0")),
                   on_off("Map Zoom and Pan", bkey("Game", "MapZoom", "1")),
                   on_off("Map Fog of War", bkey("Game", "MapFog", "1")),
                   on_off("Right-Click Identify on Loot", bkey("Game", "LootIdentify", "1")),
                   on_off("Center Cursor After Mouselook", bkey("Fixes", "CenterCursor", "1")),
               }};
  return {graphics, effects, gameplay};
}

std::wstring wide(const char* s) {
  std::wstring w;
  while (*s) w += static_cast<wchar_t>(static_cast<unsigned char>(*s++));
  return w;
}

std::string trim_lower(std::string s) {
  const size_t a = s.find_first_not_of(" \t");
  const size_t b = s.find_last_not_of(" \t");
  s = a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The value as the game reads it: "" when it falls back to the default.
bool parse_int(const std::string& s, long* v) {
  if (s.empty()) return false;
  char* end = nullptr;
  *v = std::strtol(s.c_str(), &end, 0);
  return end && *end == 0;
}

int parse_bool(const std::string& s) {  // 1, 0, -1 = not a boolean (the game uses its default)
  if (s == "1" || s == "true" || s == "on") return 1;
  if (s == "0" || s == "false" || s == "off") return 0;
  return -1;
}

// Effective value of stored text for the game (default applied).
std::string effective(const Key& key, const std::string& stored) {
  const std::string s = trim_lower(stored);
  const std::string def = trim_lower(key.def);
  switch (key.kind) {
    case Kind::integer: {
      long v;
      if (!parse_int(s, &v) && !parse_int(def, &v)) return def;
      return std::to_string(v);
    }
    case Kind::boolean: {
      int b = parse_bool(s);
      if (b < 0) b = parse_bool(def);
      return b ? "1" : "0";
    }
    case Kind::number: {
      char* end = nullptr;
      double v = std::strtod(s.c_str(), &end);
      if (s.empty() || !end || *end) v = std::atof(def.c_str());
      char buf[32];
      std::snprintf(buf, sizeof buf, "%.4f", v);
      return buf;
    }
    case Kind::text:
      return s.empty() ? def : s;
  }
  return s;
}

}  // namespace

const std::vector<Tab>& tabs() {
  static const std::vector<Tab> t = build();
  return t;
}

bool same_value(const Key& key, const std::string& stored, const std::string& value) {
  const std::string have = effective(key, stored);
  const char* p = value.c_str();
  while (true) {
    const char* bar = std::strchr(p, '|');
    const std::string one(p, bar ? bar - p : std::strlen(p));
    if (effective(key, one) == have) return true;
    if (!bar) return false;
    p = bar + 1;
  }
}

std::string Settings::raw(const Key& key) const {
  wchar_t buf[512] = {};
  GetPrivateProfileStringW(wide(key.section).c_str(), wide(key.name).c_str(), L"", buf, 512, path_.c_str());
  std::string s;
  for (const wchar_t* c = buf; *c; ++c) s += static_cast<char>(*c < 128 ? *c : '?');
  return s;
}

int Settings::current(const Row& row) const {
  std::vector<std::string> have;
  for (const Key& k : row.keys) have.push_back(raw(k));
  for (size_t c = 0; c < row.choices.size(); ++c) {
    bool all = true;
    for (size_t k = 0; k < row.keys.size() && all; ++k) all = same_value(row.keys[k], have[k], row.choices[c].values[k]);
    if (all) return static_cast<int>(c);
  }
  return -1;
}

std::string Settings::label(const Row& row) const {
  const int c = current(row);
  return c < 0 ? std::string(kCustomLabel) : row.choices[c].label;
}

bool Settings::set(const Row& row, int choice) const {
  if (choice < 0 || choice >= static_cast<int>(row.choices.size())) return false;
  const size_t cut = path_.find_last_of(L"\\/");
  if (cut != std::wstring::npos) CreateDirectoryW(path_.substr(0, cut).c_str(), nullptr);  // no-op when present
  bool ok = true;
  for (size_t k = 0; k < row.keys.size(); ++k) {
    const std::string& v = row.choices[choice].values[k];
    const std::string first = v.substr(0, v.find('|'));
    ok &= WritePrivateProfileStringW(wide(row.keys[k].section).c_str(), wide(row.keys[k].name).c_str(),
                                     wide(first.c_str()).c_str(), path_.c_str()) != FALSE;
  }
  return ok;
}

bool Settings::step(const Row& row, int dir) const {
  const int n = static_cast<int>(row.choices.size());
  if (n == 0) return false;
  const int c = current(row);
  const int next = c < 0 ? (dir > 0 ? 0 : n - 1) : ((c + dir) % n + n) % n;
  return set(row, next);
}

}  // namespace launcher
