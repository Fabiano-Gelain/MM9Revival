#include "game/item_meter.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "core/frame_stats.h"
#include "core/item_rule.h"
#include "core/log.h"
#include "core/meters.h"

namespace mm9r::item_meter {
namespace {

namespace ir = core::item_rule;

constexpr uintptr_t kPartyRva = 0xd9f38;
constexpr size_t kContainer = 0xb0;
uintptr_t g_cshell = 0;
bool g_on = false;

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

template <class T>
T rd(const void* base, size_t off) {
  T v{};
  std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof v);
  return v;
}

std::string text(const char* p) {
  std::string s;
  while (s.size() < 60 && readable(p, 1) && *p) s += *p++;
  return s;
}

template <class R, class... A>
R vcall(void* obj, size_t slot, A... a) {
  void** vt = *static_cast<void***>(obj);
  return reinterpret_cast<R(__fastcall*)(void*, void*, A...)>(vt[slot / 4])(obj, nullptr, a...);
}

const uint8_t* party() {
  const uint8_t* p = *reinterpret_cast<uint8_t* const*>(g_cshell + kPartyRva);
  return readable(p, ir::kPartySelected + 4) ? p : nullptr;
}

bool hireling(const uint8_t* p) {
  const int n = rd<int>(p, ir::kPartyFollowerCount);
  for (int i = 0; i < n && i < 3; ++i) {
    const uint8_t* f = rd<const uint8_t*>(p, ir::kPartyFollowers + size_t(i) * 4);
    if (readable(f, ir::kFollowerKind + 4) && rd<int>(f, ir::kFollowerKind) == ir::kHirelingIdentify) return true;
  }
  return false;
}

struct Skill {
  bool valid = false;
  int points = 0, rank = -1;
};

Skill skill_of(const uint8_t* p, int i) {
  Skill s;
  if (i < 0 || i >= rd<int>(p, ir::kPartyCount) || i >= 4) return s;
  uint8_t* m = rd<uint8_t*>(p, ir::kPartyMembers + size_t(i) * 4);
  if (!readable(m, ir::kMemberRank + 4 * ir::kSkillIdentify + 4)) return s;
  s.valid = true;
  s.points = vcall<int>(m, ir::kVtSkillPoints, int(ir::kSkillIdentify), 0);
  s.rank = rd<int>(m, ir::kMemberRank + 4 * ir::kSkillIdentify);
  return s;
}

void log_item(const char* where, int i, const uint8_t* item) {
  const uint8_t* rec = readable(item, 0x24) ? rd<const uint8_t*>(item, 0) : nullptr;
  if (!readable(rec, ir::kRecDifficulty + 4)) {
    CORE_LOG("items:   %s %d: unreadable", where, i);
    return;
  }
  const int diff = rd<int>(rec, ir::kRecDifficulty);
  std::string who;
  if (const uint8_t* p = party()) {
    for (int k = 0; k < 4; ++k) {
      const Skill s = skill_of(p, k);
      if (s.valid && ir::identifies(s.points, s.rank, hireling(p), diff)) who += char('1' + k);
    }
  }
  CORE_LOG("items:   %s %d: id %d \"%s\" (generic \"%s\"), type %d, quality %d, enchant %d, difficulty %d, "
           "identified %d, broken %d, characters able: %s", where, i, rd<int>(rec, ir::kRecId),
           text(rd<const char*>(rec, ir::kRecName)).c_str(), text(rd<const char*>(rec, ir::kRecGeneric)).c_str(),
           rd<int>(rec, ir::kRecType), rd<int>(item, ir::kItemQuality), rd<int>(item, ir::kItemEnchant), diff,
           item[ir::kItemIdentified], item[ir::kItemBroken], who.empty() ? "none" : who.c_str());
}

void log_container(const uint8_t* inv) {
  if (!readable(inv, ir::kInvCount + 8)) return;
  const int n = rd<int>(inv, ir::kInvCount);
  int open = 0, unid = 0;
  for (int i = 0; i < n && i < ir::kInvMax; ++i) {
    const uint8_t* it = rd<const uint8_t*>(inv, size_t(i) * 4);
    if (inv[ir::kInvRemoved + i] || !readable(it, 0x24)) continue;
    ++open;
    unid += !it[ir::kItemIdentified];
  }
  CORE_LOG("items: loot opened at frame %u: %d items, %d not identified", core::frame_stats::frames(), open, unid);
  if (const uint8_t* p = party()) {
    for (int k = 0; k < 4; ++k) {
      const Skill s = skill_of(p, k);
      if (s.valid)
        CORE_LOG("items:   character %d%s: Identify Item points %d, rank %d, power %d%s", k + 1,
                 rd<int>(p, ir::kPartySelected) == k ? " (selected)" : "", s.points, s.rank,
                 ir::power(s.points, s.rank), hireling(p) ? ", a follower identifies all" : "");
    }
  }
  for (int i = 0; i < n && i < ir::kInvMax; ++i)
    if (!inv[ir::kInvRemoved + i]) log_item("chest", i, rd<const uint8_t*>(inv, size_t(i) * 4));
}

}  // namespace

void install() {
  g_on = core::meters::add("items", core::meters::Class::light,
                           "loot screen: every item (identified, difficulty), who could identify it, right clicks");
}

bool on() { return g_on; }

void set_cshell(uintptr_t base) { g_cshell = base; }

void loot_opened(const void* screen, int green) {
  if (!g_on || !g_cshell) return;
  log_container(rd<const uint8_t*>(screen, kContainer));
  if (green >= 0) CORE_LOG("items: chest rows in green (not identified): %d", green);
}

void right_click(bool chest, const uint8_t* item, const char* action) {
  if (!g_on || !g_cshell || !item) return;
  const uint8_t* p = party();
  const int sel = p ? rd<int>(p, ir::kPartySelected) + 1 : 0;
  CORE_LOG("items: right click on the %s list, character %d: %s", chest ? "chest's" : "character's", sel, action);
  log_item(chest ? "after, chest" : "after, character's", sel, item);
}

}  // namespace mm9r::item_meter
