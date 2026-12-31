#pragma once

#include <cstdint>

namespace core::item_rule {

// The game's own Identify Item rule (cshell 0x10011970, docs/research/items.md), as the inventory applies it on a
// right click. Voice events of the character: 4 identified a weak item, 5 a powerful one, 6 not skilled enough.
constexpr int kSkillIdentify = 0x12;       // skill id
constexpr int kHirelingIdentify = 0x122;   // a follower with this kind identifies everything
enum Voice { weak = 4, powerful = 5, failed = 6 };

// Skill points (with item and spell bonuses) times the mastery: Normal x1, Expert x2, Master x3, Grand Master x50;
// rank -1 = the character cannot have the skill.
constexpr int power(int points, int rank) {
  switch (rank) {
    case -1: return -1;
    case 1: return points * 2;
    case 2: return points * 3;
    case 3: return points * 50;
    default: return points;
  }
}

constexpr bool identifies(int points, int rank, bool hireling, int difficulty) {
  return hireling || power(points, rank) >= difficulty;
}

// Repair Item (cshell 0x10011aa0) on a broken identified item: the same power from skill 0x11 against the same
// difficulty, or a follower of kind 0x11f; voice 7 repaired, 8 not skilled enough.
constexpr int kSkillRepair = 0x11;
constexpr int kHirelingRepair = 0x11f;
enum RepairVoice { repaired = 7, repair_failed = 8 };

// What a right click on an inventory item does (cshell 0x10011900). A character who cannot act (member virtual
// +0x64 true) or an identified whole item: the description. Not identified (broken or not): an identify try, always
// handled (a failure only speaks). Broken and identified: a repair try; a failure speaks and then the description.
enum class Click { description, identify, repair };
constexpr Click click_action(bool can_act, bool identified, bool broken) {
  return !can_act ? Click::description : !identified ? Click::identify : broken ? Click::repair : Click::description;
}
// True = handled, no description after it.
constexpr bool click_handled(Click c, bool ok) {
  return c == Click::identify || (c == Click::repair && ok);
}

// Font of a list row (cshell 0x10013f30): not identified green, broken red, else normal. The stock chest list draws
// every row tan (0x1002da00); ours keeps tan for identified rows and uses the inventory's green for the rest (D463).
constexpr int kFontGreen = 0x32, kFontTan = 0x3c;
constexpr int chest_font(bool identified) { return identified ? kFontTan : kFontGreen; }

// "Powerful" = worth at least (level + 5) * 100.
constexpr int voice(bool ok, int level, int value) {
  return !ok ? failed : value >= (level + 5) * 100 ? powerful : weak;
}

// Offsets in the game's objects. Item: +0 its master item record, +4 quality (0..2), +8 identified, +0xc enchantment
// (0x69 none), +0x10 broken. Record (MASTERITEMLIST.CSV row): +0 id, +4 type, +0x20 name, +0x24 generic name,
// +0x30 price, +0x3c difficulty. Inventory: item pointers from +0, removed flags +0x400, count +0x500.
constexpr int kItemQuality = 4, kItemIdentified = 8, kItemEnchant = 0xc, kItemBroken = 0x10;
constexpr int kRecId = 0, kRecType = 4, kRecName = 0x20, kRecGeneric = 0x24, kRecPrice = 0x30, kRecDifficulty = 0x3c;
constexpr int kInvRemoved = 0x400, kInvCount = 0x500, kInvMax = 0x100;
// Member: skill ranks +0x43c + 4 * skill; virtual +0xa4 = skill points (skill, 0). Party: members +4, followers +0x14,
// member count +0x60, follower count +0x64, selected +0x68; a follower's kind +0x2b8.
constexpr int kMemberRank = 0x43c, kVtSkillPoints = 0xa4, kVtCannotAct = 0x64;
constexpr int kPartyMembers = 4, kPartyFollowers = 0x14, kPartyCount = 0x60, kPartyFollowerCount = 0x64,
              kPartySelected = 0x68, kFollowerKind = 0x2b8;

}  // namespace core::item_rule
