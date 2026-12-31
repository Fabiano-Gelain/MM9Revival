// The Identify Item rule of core/item_rule.h against the game's own function (cshell.dll 0x10011970) over fake party
// and item objects (G3a). The module is mapped without running its entry point; only its voice call is replaced.
// Also the right click dispatch 0x10011900 (identify / repair / description) against click_action (G3b).
// item_rule_tests <cshell.dll>. Exit 0 = same identified flag and voice in every case.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "core/item_rule.h"

namespace ir = core::item_rule;

namespace {

int g_points, g_level, g_event, g_cannot;
uint32_t __fastcall voice(void*, void*, void*, int event) { g_event = event; return 1; }
int __fastcall points(void*, void*, int skill, int) {
  return skill == ir::kSkillIdentify || skill == ir::kSkillRepair ? g_points : 12345;
}
int __fastcall cannot_act(void*, void*) { return g_cannot; }
int __fastcall level(void*, void*, int) { return g_level; }

template <class T>
void put(uint8_t* p, size_t off, T v) { std::memcpy(p + off, &v, sizeof v); }

}  // namespace

int wmain(int argc, wchar_t** argv) {
  HMODULE m = argc > 1 ? LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES) : nullptr;
  if (!m) return std::printf("FAIL cshell.dll not mapped\n"), 1;
  const uintptr_t b = reinterpret_cast<uintptr_t>(m);
  auto* at = reinterpret_cast<uint8_t*>(b + 0x11b80);
  DWORD old;
  VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old);
  at[0] = 0xe9;
  put(at, 1, int32_t(reinterpret_cast<uintptr_t>(&voice) - (b + 0x11b80 + 5)));

  static uint8_t party[0x100], member[0x3000], follower[0x400], item[0x44], rec[0x60], screen[0x500];
  static void* vt[0x80];
  vt[0xc / 4] = reinterpret_cast<void*>(&level);
  vt[ir::kVtSkillPoints / 4] = reinterpret_cast<void*>(&points);
  vt[ir::kVtCannotAct / 4] = reinterpret_cast<void*>(&cannot_act);
  put(member, 0, &vt[0]);
  put(party, ir::kPartyMembers, &member[0]);
  put(party, ir::kPartyFollowers, &follower[0]);
  put(party, ir::kPartyCount, 1);
  put(item, 0, &rec[0]);
  put(reinterpret_cast<uint8_t*>(b + 0xd9f38), 0, &party[0]);

  const auto stock = reinterpret_cast<uint32_t(__fastcall*)(void*, void*, void*, void*)>(b + 0x11970);
  int cases = 0, bad = 0, identified = 0, seen[7] = {};
  for (int rank = -1; rank <= 3; ++rank)
    for (int pts : {0, 1, 2, 3, 4, 5, 6, 7, 10, 12, 15, 20, 30})
      for (int diff : {0, 1, 3, 6, 9, 12, 15, 20, 30})
        for (int hire = 0; hire < 2; ++hire)
          for (int price : {0, 599, 600, 5000})
            for (int lvl : {1, 45}) {
              g_points = pts, g_level = lvl, g_event = -1;
              put(member, ir::kMemberRank + 4 * ir::kSkillIdentify, rank);
              put(party, ir::kPartyFollowerCount, hire);
              put(follower, ir::kFollowerKind, ir::kHirelingIdentify);
              put(rec, ir::kRecDifficulty, diff);
              put(rec, ir::kRecPrice, price);
              item[ir::kItemIdentified] = 0;
              stock(screen, nullptr, item, member);
              const bool ok = ir::identifies(pts, rank, hire != 0, diff);
              const int v = ir::voice(ok, lvl, price);
              ++cases;
              identified += item[ir::kItemIdentified];
              if (g_event >= 4 && g_event <= 6) ++seen[g_event];
              if (bool(item[ir::kItemIdentified]) != ok || g_event != v) {
                if (++bad <= 5)
                  std::printf("FAIL rank %d points %d difficulty %d hire %d price %d level %d: game %d/%d ours %d/%d\n",
                              rank, pts, diff, hire, price, lvl, item[ir::kItemIdentified], g_event, ok, v);
              }
            }
  const bool ok = bad == 0 && seen[4] && seen[5] && seen[6];
  std::printf("%s item rule = the game's: %d cases, %d identified, voices weak %d powerful %d failed %d, %d differ\n",
              ok ? "ok  " : "FAIL", cases, identified, seen[4], seen[5], seen[6], bad);

  // The right click dispatch (0x10011900, called by the inventory with its screen) against click_action /
  // click_handled and the repair rule: flags after it, voice, handled (no description).
  const auto click = reinterpret_cast<uint32_t(__fastcall*)(void*, void*, void*)>(b + 0x11900);
  int ccases = 0, cbad = 0, kinds[3] = {}, handled_n = 0, voices[9] = {};
  for (int cannot = 0; cannot < 2; ++cannot)
    for (int idf = 0; idf < 2; ++idf)
      for (int brk = 0; brk < 2; ++brk)
        for (int rank = -1; rank <= 3; ++rank)
          for (int pts : {0, 1, 3, 5, 10})
            for (int diff : {0, 1, 6, 12, 30})
              for (int kind : {0, ir::kHirelingIdentify, ir::kHirelingRepair}) {
                g_points = pts, g_level = 1, g_event = -1, g_cannot = cannot;
                put(member, ir::kMemberRank + 4 * ir::kSkillIdentify, rank);
                put(member, ir::kMemberRank + 4 * ir::kSkillRepair, rank);
                put(party, ir::kPartyFollowerCount, kind ? 1 : 0);
                put(follower, ir::kFollowerKind, kind);
                put(rec, ir::kRecDifficulty, diff);
                put(rec, ir::kRecPrice, 100);
                item[ir::kItemIdentified] = uint8_t(idf);
                item[ir::kItemBroken] = uint8_t(brk);
                const bool handled = (click(screen, nullptr, item) & 0xff) != 0;
                const ir::Click c = ir::click_action(!cannot, idf != 0, brk != 0);
                bool ok_try = false;
                int want_voice = -1, want_id = idf, want_brk = brk;
                if (c == ir::Click::identify) {
                  ok_try = ir::identifies(pts, rank, kind == ir::kHirelingIdentify, diff);
                  want_voice = ir::voice(ok_try, 1, 100);
                  want_id = ok_try ? 1 : 0;
                } else if (c == ir::Click::repair) {
                  ok_try = ir::identifies(pts, rank, kind == ir::kHirelingRepair, diff);
                  want_voice = ok_try ? ir::repaired : ir::repair_failed;
                  want_brk = ok_try ? 0 : 1;
                }
                ++ccases;
                ++kinds[int(c)];
                handled_n += handled;
                if (g_event >= 0 && g_event < 9) ++voices[g_event];
                if (handled != ir::click_handled(c, ok_try) || g_event != want_voice ||
                    item[ir::kItemIdentified] != want_id || item[ir::kItemBroken] != want_brk) {
                  if (++cbad <= 5)
                    std::printf("FAIL click cannot %d id %d broken %d rank %d points %d diff %d kind 0x%x: game "
                                "handled %d voice %d id %d broken %d, ours %d %d %d %d\n", cannot, idf, brk, rank, pts,
                                diff, kind, handled, g_event, item[ir::kItemIdentified], item[ir::kItemBroken],
                                ir::click_handled(c, ok_try), want_voice, want_id, want_brk);
                }
              }
  const bool cok = cbad == 0 && voices[7] && voices[8] && kinds[2];
  std::printf("%s click dispatch = the game's: %d cases (description %d, identify %d, repair %d), %d handled, "
              "repaired %d, repair failed %d, %d differ\n", cok ? "ok  " : "FAIL", ccases, kinds[0], kinds[1],
              kinds[2], handled_n, voices[7], voices[8], cbad);
  return ok && cok ? 0 : 1;
}
