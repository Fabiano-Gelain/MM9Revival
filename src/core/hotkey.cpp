#include "core/hotkey.h"

#include <windows.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

namespace core {

Hotkey parse_hotkey(const char* text) {
  Hotkey k;
  std::string s = text ? text : "";
  size_t start = 0;
  while (start <= s.size()) {
    size_t plus = s.find('+', start);
    if (plus == std::string::npos) plus = s.size();
    std::string part = s.substr(start, plus - start);
    while (!part.empty() && part.front() == ' ') part.erase(part.begin());
    while (!part.empty() && part.back() == ' ') part.pop_back();
    if (part.empty()) return {};
    if (_stricmp(part.c_str(), "ctrl") == 0) k.ctrl = true;
    else if (_stricmp(part.c_str(), "shift") == 0) k.shift = true;
    else if (_stricmp(part.c_str(), "alt") == 0) k.alt = true;
    else if (part.size() == 4 && _strnicmp(part.c_str(), "num", 3) == 0 &&
             std::strchr("0123456789/*-.", part[3])) {
      // Numeric keypad digit or / * - . (digits and . need NumLock on)
      const char c = part[3];
      k.vk = c == '/' ? VK_DIVIDE : c == '*' ? VK_MULTIPLY : c == '-' ? VK_SUBTRACT : c == '.' ? VK_DECIMAL
                                                                                       : VK_NUMPAD0 + (c - '0');
    } else if ((part[0] == 'F' || part[0] == 'f') && part.size() >= 2 && part.size() <= 3) {
      const int f = std::atoi(part.c_str() + 1);
      if (f < 1 || f > 24) return {};
      k.vk = VK_F1 + f - 1;
    } else if (part.size() == 1 && std::isalnum(static_cast<unsigned char>(part[0]))) {
      k.vk = std::toupper(static_cast<unsigned char>(part[0]));
    } else {
      return {};
    }
    start = plus + 1;
  }
  return k;
}

bool hotkey_held(const Hotkey& k) {
  if (!k.vk) return false;
  auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
  return down(k.vk) && down(VK_CONTROL) == k.ctrl && down(VK_SHIFT) == k.shift && down(VK_MENU) == k.alt;
}

namespace {

struct Watch {
  Hotkey key;
  void (*on_press)();
};

bool our_window_in_front() {
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

DWORD WINAPI watch_thread(void* arg) {
  const Watch w = *static_cast<Watch*>(arg);
  delete static_cast<Watch*>(arg);
  HotkeyEdge edge;
  for (;;) {
    if (edge.pressed(hotkey_held(w.key) && our_window_in_front())) w.on_press();
    Sleep(50);
  }
}

}  // namespace

bool watch_hotkey(const Hotkey& k, void (*on_press)()) {
  if (!k.vk || !on_press) return false;
  Watch* w = new Watch{k, on_press};
  HANDLE th = CreateThread(nullptr, 0, watch_thread, w, 0, nullptr);
  if (!th) {
    delete w;
    return false;
  }
  CloseHandle(th);
  return true;
}

}  // namespace core
