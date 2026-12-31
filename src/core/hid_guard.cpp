#include "core/hid_guard.h"

#include <atomic>
#include <mutex>
#include <vector>

#include "core/hook.h"
#include "core/log.h"

namespace core::hid_guard {
namespace {

using GetCapsFn = NTSTATUS(__stdcall*)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);
using GetValueCapsFn = NTSTATUS(__stdcall*)(HIDP_REPORT_TYPE, PHIDP_VALUE_CAPS, PUSHORT, PHIDP_PREPARSED_DATA);

GetCapsFn g_orig = nullptr;
GetValueCapsFn g_value_caps = nullptr;
std::atomic<int> g_hits{0};
bool g_installed = false;

NTSTATUS __stdcall guarded_get_caps(PHIDP_PREPARSED_DATA pp, PHIDP_CAPS caps) {
  const NTSTATUS st = g_orig(pp, caps);
  if (st != HIDP_STATUS_SUCCESS || !caps || !caps->NumberInputValueCaps) return st;
  USHORT n = caps->NumberInputValueCaps;
  std::vector<HIDP_VALUE_CAPS> vc(n);
  if (g_value_caps(HidP_Input, vc.data(), &n, pp) != HIDP_STATUS_SUCCESS) return st;
  const unsigned usages = count_value_usages(vc.data(), n);
  if (!overruns(caps->NumberInputValueCaps, usages)) return st;
  ++g_hits;
  CORE_LOG("hid_guard: collection page %04x usage %04x rejected (%u input value usages for %u caps)",
           caps->UsagePage, caps->Usage, usages, caps->NumberInputValueCaps);
  return HIDP_STATUS_INVALID_PREPARSED_DATA;
}

}  // namespace

unsigned count_value_usages(const HIDP_VALUE_CAPS* caps, unsigned n) {
  unsigned usages = 0;
  for (unsigned i = 0; i < n; ++i) {
    const HIDP_VALUE_CAPS& c = caps[i];
    usages += c.IsRange && c.Range.UsageMax >= c.Range.UsageMin ? c.Range.UsageMax - c.Range.UsageMin + 1u : 1u;
  }
  return usages;
}

bool install() {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  if (g_installed) return true;
  wchar_t path[MAX_PATH];
  GetSystemDirectoryW(path, MAX_PATH);
  wcscat_s(path, L"\\hid.dll");
  HMODULE hid = LoadLibraryW(path);
  void* get_caps = hid ? reinterpret_cast<void*>(GetProcAddress(hid, "HidP_GetCaps")) : nullptr;
  g_value_caps = hid ? reinterpret_cast<GetValueCapsFn>(GetProcAddress(hid, "HidP_GetValueCaps")) : nullptr;
  if (!g_value_caps) {
    CORE_LOG("hid_guard: hid.dll or HidP_GetValueCaps not found: guard not installed");
    return false;
  }
  g_installed = hook::install_api(get_caps, reinterpret_cast<void*>(&guarded_get_caps),
                                  reinterpret_cast<void**>(&g_orig), "HidP_GetCaps (hid guard)");
  return g_installed;
}

int hits() { return g_hits.load(); }

}  // namespace core::hid_guard
