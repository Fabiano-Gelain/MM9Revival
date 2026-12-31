#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

// Mouse speed in an engine config file: one `scale "##mouse" "##x-axis" <v>` line per axis (what the mouse uses) and
// the console variable "MouseSensitivity" (what the options slider shows). The slider always writes both alike, so
// factory scales next to another slider value mean that nobody chose that speed (input_window.md).
namespace core::mouse_config {

inline bool near_to(double a, double b) { return std::fabs(a - b) < 2e-6; }

// Start and length of the number after `key` on a line that begins with it; false when there is none.
inline bool find_value(const std::string& s, const std::string& key, size_t* at, size_t* len) {
  for (size_t p = 0; (p = s.find(key, p)) != std::string::npos; ++p) {
    if (p != 0 && s[p - 1] != '\n') continue;
    const size_t b = s.find_first_not_of(" \"", p + key.size());
    if (b == std::string::npos) return false;
    const size_t e = s.find_first_of(" \"\r\n", b);
    *at = b;
    *len = (e == std::string::npos ? s.size() : e) - b;
    return *len > 0;
  }
  return false;
}

// Replaces the factory speed by `wanted`, or by the slider's own value when the player had set one (a "restore
// defaults" of the keys resets the scales alone). Returns the speed written, 0 when the text was left as is.
inline double soften_factory(std::string* text, double factory_scale, double factory_slider, double wanted) {
  static const char* const kAxes[] = {"scale \"##mouse\" \"##x-axis\"", "scale \"##mouse\" \"##y-axis\""};
  static const char kSlider[] = "\"MouseSensitivity\"";
  size_t at = 0, len = 0;
  for (const char* axis : kAxes) {
    if (!find_value(*text, axis, &at, &len) || !near_to(std::atof(text->substr(at, len).c_str()), factory_scale)) return 0;
  }
  double speed = wanted;
  const bool slider = find_value(*text, kSlider, &at, &len);
  if (slider) {
    const double v = std::atof(text->substr(at, len).c_str());
    if (near_to(v, factory_scale)) return 0;  // chosen on the slider
    if (v > 0 && !near_to(v, factory_slider)) speed = v;
  }
  char num[32];
  std::snprintf(num, sizeof num, "%.6f", speed);
  if (slider) text->replace(at, len, num);
  else text->insert(0, std::string(kSlider) + " \"" + num + "\"\r\n");
  for (const char* axis : kAxes) {
    if (find_value(*text, axis, &at, &len)) text->replace(at, len, num);
  }
  return speed;
}

}  // namespace core::mouse_config
