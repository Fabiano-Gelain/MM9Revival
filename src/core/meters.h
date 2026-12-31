#pragma once

#include <string>

namespace core::meters {

// light: on in every build the player runs; heavy: on only with the test profile (METERS.md).
enum class Class { light, heavy };

// Reads the single test-profile switch and the per-meter overrides ([Meters] <name>=0|1) from the INI.
void configure(const char* section, const char* key);
bool test_profile();

// Text of a test key ([Debug] <name>): the ini's value when written there, else `def` while the test profile or [Debug]
// TestKeys=1 is on, else "" (a player's build has no test keys).
std::string test_key(const char* name, const char* def);

// Registers a meter and returns whether it is on. Every meter calls this, so the startup list in the
// log is complete and a new heavy meter joins the test profile with no other change.
bool add(const char* name, Class cls, const char* answers);

// One log line per registered meter: name, class, on/off, question it answers.
void log_all();

}  // namespace core::meters
