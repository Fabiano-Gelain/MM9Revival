#pragma once

namespace core {

// A key combination such as "Num1" or "Ctrl+Shift+F11" (modifiers Ctrl, Shift, Alt; keys F1-F24, A-Z, 0-9,
// numeric keypad Num0-Num9 and Num/ Num* Num- Num. ; keypad digits and . are seen only with NumLock on).
struct Hotkey {
  int vk = 0;  // 0 = none / invalid
  bool ctrl = false, shift = false, alt = false;
};

Hotkey parse_hotkey(const char* text);

// True while the whole combination is down (polled; RegisterHotKey would need a window of ours).
bool hotkey_held(const Hotkey& k);

// One event per press: true on the poll where the combination goes down, false while it stays held.
struct HotkeyEdge {
  bool was_down = false;
  bool pressed(bool down) {
    const bool fire = down && !was_down;
    was_down = down;
    return fire;
  }
};

// Starts a thread that polls k every 50 ms and calls on_press once per press, only while a window of
// this process is in front (so a key typed in another program is ignored). False when k is invalid.
bool watch_hotkey(const Hotkey& k, void (*on_press)());

}  // namespace core
