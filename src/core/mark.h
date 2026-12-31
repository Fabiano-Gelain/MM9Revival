#pragma once

namespace core::mark {

// Mark key: the player presses it the moment something looks wrong (hitch, glitch, short freeze), and the
// log gets "mark N: frame F; private=.. virtual=.. largest_free=.. MB", so triage can line the moment up
// with the other meters. N counts from 1 per session.

// Writes one mark line now; safe from any thread. Returns the mark number.
int record();

// Marks recorded so far this session (other meters poll it to dump their state at a mark).
int count();

// Watches the key (text as in parse_hotkey, e.g. "Ctrl+Shift+F10") and beeps on each mark.
// Returns false (and logs it) when the key text is invalid.
bool start(const char* key_text);

}  // namespace core::mark
