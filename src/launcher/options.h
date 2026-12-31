#pragma once

#include <string>
#include <vector>

// Launcher rows (D467, D470-D476, D487): each row sets one or more ini keys to one of its offered choices.
namespace launcher {

// How the game reads a key, so a value is compared as the game would see it.
enum class Kind { integer, boolean, text, number };

struct Key {
  const char* section;
  const char* name;
  Kind kind;
  const char* def;  // the game's default when the key is missing
};

struct Choice {
  std::string label;
  // One value per key of the row. "a|b": a is written, any of them matches.
  std::vector<std::string> values;
};

struct Row {
  const char* name = nullptr;  // nullptr = a divider line
  std::vector<Key> keys;
  std::vector<Choice> choices;
};

struct Tab {
  const char* name;
  std::vector<Row> rows;
};

const std::vector<Tab>& tabs();

constexpr const char* kCustomLabel = "Custom (ini)";

// The settings file the game reads (mm9revival\mm9revival.ini), read and written key by key so that every other
// line, comments included, stays as it is.
class Settings {
 public:
  explicit Settings(std::wstring ini_path) : path_(std::move(ini_path)) {}
  const std::wstring& path() const { return path_; }
  // Index of the choice matching every key now, -1 if none (D484: Custom).
  int current(const Row& row) const;
  std::string label(const Row& row) const;
  // Writes the choice's values; false if a key could not be written.
  bool set(const Row& row, int choice) const;
  // Next (+1) or previous (-1) choice from the current one; from Custom, +1 = first, -1 = last.
  bool step(const Row& row, int dir) const;
  // The raw value of a key as stored ("" when missing).
  std::string raw(const Key& key) const;

 private:
  std::wstring path_;
};

// True if `stored` (raw ini text, "" = missing) reads as `value` for the game (value may hold "a|b" aliases).
bool same_value(const Key& key, const std::string& stored, const std::string& value);

}  // namespace launcher
