"""Save slots on disk (G1a): which slot each save holds, which save the stock menu shows per slot, minisaves per slot.

Usage:
  py -3 tools/saves.py [<game dir>]      report; exit 1 when two saves share a slot or a slot is out of range

Facts (docs/research/saves_state.md "Slots"):
- .HDR = 0x1d518-byte header read by the save/load screen: +0x00 world path (0x50 bytes), +0x50 slot (dword),
  +0x54 a dword, +0x58 200x150 thumbnail (30000 dwords); the rest of the file is not read by the list.
- The screen has 10 fixed slot controls; the list fills control [slot] from each .HDR in FindFirstFile order, so a
  later save with the same slot replaces the earlier one (the earlier is not shown). Slot 0 = quicksave,
  1 = autosave; the save screen refuses slots 0-1.
- Minisaves\\<world>_<n>.<slot>: the other worlds' state of the save in <slot>; the engine passes the slot as a signed
  char (movsx), so slots 0..127 give distinct files.
"""
import glob
import os
import struct
import sys

GAME = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'
HDR_LIST_BYTES = 0x1d518
SLOT_OFF = 0x50
STOCK_SLOTS = 10
MAX_SLOT = 127


def read_hdr(path):
    """(world, slot) from a .HDR; None when it is shorter than the list read."""
    with open(path, 'rb') as f:
        b = f.read(SLOT_OFF + 4)
    if len(b) < SLOT_OFF + 4 or os.path.getsize(path) < HDR_LIST_BYTES:
        return None
    world = b[:SLOT_OFF].split(b'\0')[0].decode('latin-1')
    return world, struct.unpack_from('<i', b, SLOT_OFF)[0]


def scan(game):
    """Saves in FindFirstFile order (NTFS: case-insensitive name order) and minisave counts per slot."""
    saves = []
    for p in sorted(glob.glob(os.path.join(game, 'SaveGames', '*.HDR')), key=lambda s: os.path.basename(s).lower()):
        name = os.path.splitext(os.path.basename(p))[0]
        h = read_hdr(p)
        saves.append({'name': name, 'world': h[0] if h else None, 'slot': h[1] if h else None,
                      'mm9': os.path.exists(os.path.splitext(p)[0] + '.MM9')})
    mini = {}
    for p in glob.glob(os.path.join(game, 'Minisaves', '*.*')):
        ext = os.path.splitext(p)[1][1:]
        if ext.lstrip('-').isdigit():
            mini[int(ext)] = mini.get(int(ext), 0) + 1
    return saves, mini


def analyse(saves):
    """Menu view (last save per stock slot wins), hidden saves, shared slots, slots out of range."""
    shown, by_slot = {}, {}
    for s in saves:
        if s['slot'] is None:
            continue
        by_slot.setdefault(s['slot'], []).append(s['name'])
        if 0 <= s['slot'] < STOCK_SLOTS:
            shown[s['slot']] = s['name']
    shared = {k: v for k, v in by_slot.items() if len(v) > 1}
    hidden = [n for k, v in by_slot.items() for n in v if 0 <= k < STOCK_SLOTS and n != shown[k]]
    bad = [s['name'] for s in saves if s['slot'] is None or not 0 <= s['slot'] <= MAX_SLOT]
    return shown, shared, sorted(hidden), bad


def main():
    game = sys.argv[1] if len(sys.argv) > 1 else GAME
    saves, mini = scan(game)
    shown, shared, hidden, bad = analyse(saves)
    print('saves: %d .HDR files' % len(saves))
    for s in saves:
        print('  slot %4s  %-22s %-28s%s' % (s['slot'], s['name'], s['world'],
                                            '' if s['mm9'] else '  (no .MM9)'))
    print('menu (stock 10 slots): ' + ', '.join('%d=%s' % (k, shown.get(k, '-')) for k in range(STOCK_SLOTS)))
    print('hidden by a later save in the same slot: %s' % (', '.join(hidden) or 'none'))
    for k in sorted(shared):
        print('shared slot %d (one set of minisaves, %d files): %s' % (k, mini.get(k, 0), ', '.join(shared[k])))
    print('minisave files per slot: ' + ', '.join('%d:%d' % (k, mini[k]) for k in sorted(mini)))
    if bad:
        print('unreadable or out-of-range slot: ' + ', '.join(bad))
    return 1 if shared or bad else 0


if __name__ == '__main__':
    sys.exit(main())
