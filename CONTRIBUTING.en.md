# Contributing to TLOU Co-op

🇧🇷 [Versão em português](CONTRIBUTING.md)

Thanks for wanting to help! This is a reverse-engineering-heavy community project, so every kind of help counts: testing with a friend, research notes, code, docs and screenshots.

## Good first contributions

- **Test with a friend** and open an issue with what worked, what didn't, your network setup (LAN / Tailscale / ZeroTier / Radmin) and `T1X.Coop.log` from both PCs.
- **Pick an open problem** from [docs/ARCHITECTURE.md](docs/ARCHITECTURE.en.md#open-problems) — companion crouch/aim is the most wanted.
- **Map more natives**: find argument lists with the debug console and add them to the table in the architecture doc.

## Ground rules

1. **Never let the mod fault.** Read/write game memory only through `SafeRead` / `WriteProcessMemory`; the game's crash reporter runs before any `__except`.
2. **Script natives and the script manager run on the game thread** (`Tick()` / `RunOnGameThread`).
3. **Trust boundary:** anything from the network is untrusted — validate size, source and values like `PeerRecvThread` does.
4. **No game assets or code** in the repo, and no help with piracy. You need a legitimate copy of the game.
5. Keep changes small and focused; explain *why* in the PR, with evidence (log lines, screenshots, before/after).

## Dev setup

See **Building from source** in the [README](README.en.md#building-from-source). Clone with `--recursive` (inipp is a submodule). The tools assume the repo sits inside the game folder, or that `$env:TLOU_DIR` points to it.

Commit messages: short imperative summary line, then details.
