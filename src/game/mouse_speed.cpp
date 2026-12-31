#include "game/mouse_speed.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>

#include "core/ini.h"
#include "core/log.h"
#include "core/mouse_config.h"

namespace mm9r::mouse_speed {
namespace {

constexpr double kFactoryScale = 0.011991;   // defaults.cfg and the shipped autoexec.cfg
constexpr double kFactorySlider = 0.004625;  // cshell.dll 0x1009fd39, when autoexec.cfg has none
constexpr double kMin = 0.0005, kMax = 0.015;  // the options slider

bool read_all(const std::wstring& path, std::string* out) {
  FILE* f = _wfopen(path.c_str(), L"rb");
  if (!f) return false;
  char b[4096];
  for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) out->append(b, n);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  return ok;
}

// Through a second file, so that a failure never leaves the config cut (an empty one crashes the game at start).
bool replace_all(const std::wstring& path, const std::string& text) {
  const std::wstring tmp = path + L".mm9r";
  FILE* f = _wfopen(tmp.c_str(), L"wb");
  if (!f) return false;
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = std::fclose(f) == 0 && ok;
  ok = ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
  if (!ok) DeleteFileW(tmp.c_str());
  return ok;
}

}  // namespace

void apply(const std::wstring& game_dir) {
  const double wanted = std::atof(core::ini::get_str("Game", "MouseSpeed", "0.00297").c_str());
  if (!(wanted >= kMin && wanted <= kMax)) {
    CORE_LOG("mouse_speed: off ([Game] MouseSpeed)");
    return;
  }
  const std::wstring path = game_dir + L"\\autoexec.cfg";
  std::string text;
  if (!read_all(path, &text) || text.empty()) {
    CORE_LOG("mouse_speed: autoexec.cfg not readable or empty, left as is");
    return;
  }
  const double speed = core::mouse_config::soften_factory(&text, kFactoryScale, kFactorySlider, wanted);
  if (speed == 0) CORE_LOG("mouse_speed: not the factory speed, left as is");
  else if (replace_all(path, text)) CORE_LOG("mouse_speed: factory %.6f -> %.6f in autoexec.cfg", kFactoryScale, speed);
  else CORE_LOG("mouse_speed: autoexec.cfg could not be written (error %lu)", GetLastError());
}

}  // namespace mm9r::mouse_speed
