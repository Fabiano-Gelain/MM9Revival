# Items and the loot screen

Meters: `items` (loot list, identified flags, skills, right clicks), `tests/item_rule_tests.cpp` (the rule against the
game's own function). Layout of the loot screen: hud_ui.md.

Status: done (G3a research, G3b built: option A with the game's own dispatch, D464; play test approved 2026-12-20).

## Item object (cshell.dll, VA at preferred base 0x10000000)
- Item, 0x44 bytes (ctor 0x10047330): +0 master record, +4 quality 0..2, +8 identified (ctor 1), +0xc enchantment (0x69 none), +0x10 broken, +0x14, +0x18, +0x1c added price, +0x20 (decompile, 2026-12-20)
- Record = row of DATA/MASTERITEMLIST.CSV: +0 id, +4 type, +0x20 name, +0x24 generic name ("Short Sword"), +0x28 text, +0x2c icon, +0x30 price, +0x34 skill, +0x3c difficulty (getters 0x10047410.. + CSV columns, 2026-12-20)
- Difficulty values in the CSV: 0, 1, 3, 6, 9, 12, 15, 20, 30; potions, scrolls, wands, skill books 0; letters and quest items 9 or 20 (count, 2026-12-20)
- Item stream (0x10048070) carries the identified byte both ways, so the flag is kept in saves and between screens (decompile, 2026-12-20)
- Random treasure is made by the server (object.lto 0x10046eb0) with identified = 0 for every item it draws (decompile, 2026-12-20)
- Inventory: item pointers from +0 (max 256), removed flags +0x400, count +0x500, items left +0x504, walk index +0x508 (0x10048410, 0x10048650, decompile, 2026-12-20)
- `0x10013e90` | shown name: not identified = the generic name only; identified = the name with its enchantment (decompile, 2026-12-20)

## Identify rule (inventory screen)
- The game's help text: "automatically applied when you right-click on an unidentified inventory item. If your character's skill is high enough, the item is identified" (SKILL AND MASTERY DESC.CSV, 2026-12-20)
- `0x10011900` | right click on an item: broken and identified -> repair 0x10011aa0 (skill 0x11); not identified -> identify 0x10011970; else the description (decompile, 2026-12-20)
- `0x10011970` | identify (thiscall screen; item, member): power = skill 0x12 points (member virtual +0xa4) x rank (member +0x43c + 4 x 0x12: 0 x1, 1 x2, 2 x3, 3 x50, none = -1) (disassembly, 2026-12-20)
- Identified when power >= difficulty, or a follower with kind 0x122 is in the party (+0x14, count +0x64); no chance roll, no cost, may be tried again (disassembly, 2026-12-20)
- Voice: 4 weak item, 5 powerful (value >= (level + 5) x 100), 6 not skilled enough ("%s isn't skilled enough to identify the item") (disassembly + PCVOICES CSV, 2026-12-20)
- `core/item_rule.h` = the game's function in 9360 of 9360 cases (item_rule_tests, 2026-12-20)
- `0x10011900` | dispatch (thiscall inventory screen; item): member cannot act (virtual +0x64) or identified whole item -> false; not identified -> identify, true even on a failure; broken and identified -> repair, false on a failure; false = description 0x1000a840 (item_rule_tests, 2026-12-20)
- `0x10011aa0` | repair: skill 0x11 power x rank as identify, against the same difficulty, or a follower of kind 0x11f; voice 7 repaired, 8 failed; clears +0x10 by 0x100482b0(item, 0) (item_rule_tests, 2026-12-20)
- Inventory screen object: 0x430 bytes made once at game start (0x10007380 from the game client init), kept in 0x100d9e28; its own voice handle +0x42c (decompile, 2026-12-20)
- After a handled click the inventory calls 0x10013f30 (row, item) and its detail panel 0x100107a0 (decompile 0x100057xx, 2026-12-20)
- `0x10013f30` | refreshes a list row after it: name, font 0x32 not identified, 0x3b normal, 0x31 broken (decompile, 2026-12-20)
- Fonts: 0x31 SmallFontRed, 0x32 SmallFontGreen, 0x3b SmallFont, 0x3c SmallFontTan, all 128-size sheets (0x100a1a90, decompile, 2026-12-20)

## Loot screen
- Chest and character rows: a 0x20 container (0x10004f50) with child 0 the icon and child 1 the text (0x10030b50); row vcall +0xc(1) = the text, text +0xd4 (text, 0), font +0x100 (font); font object = 0x100a2050 (thiscall 0x100df8a8; id) (decompile, 2026-12-20)
- The chest list is filled once, when the screen is built (0x1002da00 from the screen build), in the container walk order; rows only leave it (taken) (decompile, 2026-12-20)
- `0x1002e190` calls the base handler 0x10033220 (screen, point) first (decompile, 2026-12-20)
- `0x1002da00` | fills the chest list from the container +0xb0: every row in font 0x3c, the identified flag is not looked at; so the green is missing there but the generic name shows (decompile, 2026-12-20)
- `0x1002dcf0`, `0x1002e300` | character's side (list +0x98): fonts 0x32 / 0x3b / 0x31 as in the inventory (a row just taken never gets the red) (decompile, 2026-12-20)
- Both lists hold the real item objects (row +0x1c); taking one moves the pointer, so a flag set in the chest stays (0x1002e460, decompile, 2026-12-20)
- Portraits already pick the character: ids 6-9 (keys 1-4), Tab = next; the party's selected index +0x68 changes and the right side shows that inventory (0x1002e050, 0x1002e5a0, decompile, 2026-12-20)
- `0x1002e190` | right button down (vtable 0x100c13a0 slot +0x28): finds the row, opens the description 0x1002eb80; never identifies or repairs (disassembly, 2026-12-20)
- `0x1002f200` | the loot screen's own voice call (thiscall screen; member, event), same as the inventory's 0x10011b80 (decompile, 2026-12-20)
- Items left in the chest are lost on exit (the game asks first, GAMETEXT.TXT 0x1fc), nothing to save there (2026-12-20)
- In game (save `Loot`, Guberland): chest shows "Spell Book" in tan, real id 313 "Wound", difficulty 0; only character 4 has the skill (4 points, rank 0); right click with 4 selected only opens the description; taken, it is green on the character's side (`items` meter + user, 2026-12-20)

## Options for G3b
- A (proposed): hook 0x1002e190; a not identified item under the mouse goes through the game's rule with the selected character, voice by 0x1002f200, row refreshed as 0x10013f30 does; chest rows colored after 0x1002da00
- B: call the game's 0x10011900 with the loot screen as `this`: rejected, it writes its sound handle at +0x42c, past the loot screen's own fields
- C: identify everything on opening with the best character: not what the user asked (D460)
- Test save: `Loot` (party in front of the closed chest, one unidentified spell book, character 4 able) (2026-12-20)
- The green font (0x32 SmallFontGreen) is a cipher on purpose: "Spell Book" shows as "Rmhii Cnnj"; that look is what "not identified" means in the game; identified, the row shows the real name in the normal font (user + runs green_ours/green_gog, same on GOG and ours, 2026-12-20)
- Text control (vtable 0x100be644, 0x84 bytes): +0x38..+0x44 rect, +0x48 font, +0x4c text, +0x54 color, +0x58 second color, +0x70 font id it was made with; setup +0xd0 (x, y, w, h, font, color, color2, convert) (decompile, 2026-12-20)
- Text colors 0x100a1a70 (fonts; index): 0 = 0x00fefefe (chest, tan font), 1 = 0 (character's rows, green/normal/red fonts) (loot_identify log, 2026-12-20)

## Loot bags dropped by enemies (TreasureBag, object.lto)
- `0x1007a4b0` | drop start (vtable +0x254, called after the spawn at 0x1001adfa): alpha 0, fade-in flag +0x488, "remove when far" flag +0x48a (disassembly, 2026-12-31)
- `0x1007a0d0` | far check (vtable +0x260): true when +0x48a is set, no fade-out runs and the 3D distance bag to player (0x102b8cfc) is >= 960 units (float at 0x10179924) (disassembly, 2026-12-31)
- `0x1007a530` | starts the fade-out (vtable +0x258), alpha -= step per update, object and content removed at 0; nothing cancels it when the player comes back (disassembly, 2026-12-31)
- The far check runs in every bag update (0x1007a150; 0x100bc860 re-arms the update at 0.01 s), also during the fade-in: a bag dropped 960 units or more away is at alpha 0 and goes in its first update, never seen (disassembly, 2026-12-31)
- No lifetime in the bag's update: within 960 units it stays (decompile, 2026-12-31)
- Stock rule, not ours. For scale: the day FarZ of THJORGARD is 4500, 960 is about a fifth of it (camera.md, 2026-12-31)
- User: bags take about 2 s to show and vanish when walking away or when the enemy dies far away (seen in game, 2026-12-31)
- Fix D620: far check answers no; before each fade-in update the alpha is raised so the whole fade takes 0.5 s (`game/loot_bags.cpp`, `core/loot_fade.h`; unit test 30 to 1000 fps, 2026-12-31)
- Play session: 1 bag kept that the stock rule would have deleted (Thjorgard, log), still there when the user came back; clean session, no fade logged in it (seen in game, 2026-12-31)
- Second play session (Thjorgard, 180 fps): 3 bags dropped, shown after 485, 500, 500 ms; 2 of them fell 960 units or more away and stayed; 178 fps, clean session (log + user, 2026-12-31)
