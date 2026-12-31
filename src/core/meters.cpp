#include "core/meters.h"

#include <vector>

#include "core/ini.h"
#include "core/log.h"

namespace core::meters {
namespace {
struct Meter {
  const char* name;
  Class cls;
  const char* answers;
  bool on;
  bool overridden;
};
std::vector<Meter>& list() {
  static std::vector<Meter> v;
  return v;
}
bool g_test_profile = false;
}  // namespace

void configure(const char* section, const char* key) { g_test_profile = ini::get_bool(section, key, false); }

bool test_profile() { return g_test_profile; }

std::string test_key(const char* name, const char* def) {
  static const bool on = ini::get_bool("Debug", "TestKeys", false);
  return ini::get_str("Debug", name, g_test_profile || on ? def : "");
}

bool add(const char* name, Class cls, const char* answers) {
  const int forced = ini::get_int("Meters", name, -1);
  const bool on = forced >= 0 ? forced != 0 : (cls == Class::light || g_test_profile);
  list().push_back({name, cls, answers, on, forced >= 0});
  return on;
}

void log_all() {
  CORE_LOG("meters: test profile %s, %d registered", g_test_profile ? "ON" : "off", int(list().size()));
  for (const Meter& m : list())
    CORE_LOG("meter: %-16s %-5s %-3s%s | %s", m.name, m.cls == Class::light ? "light" : "heavy", m.on ? "on" : "off",
             m.overridden ? " (ini override)" : "", m.answers);
}

}  // namespace core::meters
