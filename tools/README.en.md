# tools/

🇧🇷 [Versão em português](README.md)

PowerShell helpers that talk to the running mod through its control server (`UDP 127.0.0.1:47600`). They assume this repo lives inside the game folder, or that `$env:TLOU_DIR` points to the game folder.

| Script | Purpose |
|---|---|
| `coopctl.ps1 "<cmd>"` | Send one control command and print the reply (see docs/ARCHITECTURE.md). |
| `pad.ps1 a:100 stick:0,32000,0,0:2000 …` | Virtual-pad macros (buttons, sticks, hold times). |
| `restart-game.ps1` | Copy the freshly built ASI into the game and restart it. |
| `play-task.ps1 -Chapter N -Task M` | Jump to a chapter/task through the dev menu from the title screen. |
| `fakepeer.ps1 -Track coop-x.track -Loop` | Stand-in for the second PC over real UDP (`-Static`, `-Health`, `-Task`). |
| `package.ps1` | Build `dist/TLOU-Coop-*.zip` (needs `$env:UAL_DLL`). |
| `console.ps1` | Tail the engine debug console (`bShowDebugConsole = true`). |
| `capture-burst.ps1` | Screen frames for GIFs. |
| `ahead.ps1`, `movetest.ps1`, `crouchquiz*.ps1` | Companion movement / stance experiments. |
| `statediff.ps1`, `objdiff.ps1`, `followers.ps1`, `vtsimilar.ps1`, `handleslot.ps1` | Memory research (find fields, classes, handles). |
| `focus.ps1`, `key.ps1`, `keypost.ps1` | Input experiments (the game ignores injected keyboard; use `pad.ps1`). |
| `re/` | Static analysis: capstone disassembler, string/displacement xrefs, vtable finder, memory scanner, Ghidra headless scripts. |
