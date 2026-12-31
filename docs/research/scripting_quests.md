# Scripting and quests

Meters: (defined when researched).

Status: partial (F0.5 light pass: script files only).

## Scripts
- SCRIPTS.REZ: 715 `.SCR` + 87 `.INC` plain-text scripts (rez.py, 2026-12-04)
- Syntax sample: `;` comments, `#include X.inc`, labels `:Main`, event bindings `OnPostStartWorld <label>`, `OnPostMiniSaveLoad <label>` (DRANGHEIMGUARDBASIC.SCR, 2026-12-04)
- scompile.exe (script compiler) ships in the game root; ? the game compiles or interprets .SCR at run time (not traced)
