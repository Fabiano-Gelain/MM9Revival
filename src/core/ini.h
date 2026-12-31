#pragma once

#include <string>

namespace core::ini {

// Settings file read through GetPrivateProfile* (UTF-16 path). Missing keys return the default.
void set_path(const wchar_t* path);
const std::wstring& path();
// Names the environment variable that may hold the path of an INI whose keys take precedence (automatic runs).
void set_override_env(const wchar_t* name);
// That path, "" when no variable is named or it is unset.
std::wstring override_file();
int get_int(const char* section, const char* key, int def);
bool get_bool(const char* section, const char* key, bool def);
std::string get_str(const char* section, const char* key, const char* def);

}  // namespace core::ini
