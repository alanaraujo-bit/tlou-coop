<div align="center">

# TLOU Co-op

### Campaign co-op for *The Last of Us Part I* on PC — one of you is Joel, the other is Ellie.

[![Status](https://img.shields.io/badge/status-experimental%20v0.3-orange?style=for-the-badge)](#roadmap)
[![Game](https://img.shields.io/badge/TLOU%20Part%20I-v1.1.3%20(build%203817329)-2e7d32?style=for-the-badge)](#requirements)
[![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078d4?style=for-the-badge&logo=windows)](#requirements)
[![License](https://img.shields.io/badge/license-MIT-blue?style=for-the-badge)](LICENSE)

**🇧🇷 [Leia em português](README.pt-BR.md)**

<img src="docs/images/hero-host-view.jpg" alt="Joel in the alley while Ellie, driven by the second player, walks beside him" width="100%">

<sub>Joel's PC. The Ellie walking up the alley is the other player, steered over the network. Top-left: the co-op HUD.</sub>

</div>

---

## What is this?

*The Last of Us Part I* has no multiplayer campaign. **TLOU Co-op** is an open-source mod that turns the companion into a second human player:

- Two PCs each run their own copy of the game, on the same chapter.
- Player 1 (**host**) plays Joel. Player 2 (**companion**) plays Ellie — the mod switches them to the game's own playable-Ellie setup.
- On each machine, the companion NPC becomes the other player: she walks, jogs and runs to where your friend actually is, using the game's own animation and navigation.
- A small HUD tells you if you're connected, how your partner is doing, and warns you if you drifted into different sections.

It's early and rough, but it already *feels* like playing together. The long-term goal is a co-op that is as close to native as reverse engineering allows — and it's a community project, so come help.

<div align="center">
<img src="docs/images/ellie-follows.gif" alt="Ellie walking down the alley to where the remote player stands" width="70%">
<br><sub>Ellie follows the remote player with her own walk/run animations (not a teleporting ghost).</sub>
</div>

## Features

| | |
|---|---|
| 🎮 **Two roles** | `host` plays Joel; `companion` is automatically respawned as playable Ellie (the game pauses for ~10 s while it switches). |
| 🧍 **Natural puppet** | The companion NPC is steered with the game's own `npc-move-to`, so she paths, turns and changes gait like the real AI. Teleports only if she falls more than 8 m behind. |
| 📡 **Lightweight netcode** | 96-byte UDP state packets at ~60 Hz: position, rotation, stance, current task and health. Packets from any IP other than your partner's are dropped. |
| 🟢 **Co-op HUD** | Connected / waiting / *different section* / *partner down*, plus partner health. |
| 🧰 **One-click install** | `INSTALAR.ps1` asks "Joel or Ellie?" and your friend's IP, then copies files and writes the config. |
| 🧪 **Testable without a friend** | A fake peer (`tools/fakepeer.ps1`) replays recorded movement over real UDP, so the whole network path can be tested on one PC. |

### The HUD

| State | What it looks like |
|---|---|
| Connected | ![connected](docs/images/hud-connected.png) |
| Waiting for partner | ![waiting](docs/images/hud-waiting.png) |
| Different section | ![different](docs/images/hud-different-task.png) |
| Partner down | ![down](docs/images/hud-partner-down.png) |

<table>
<tr>
<td width="50%"><img src="docs/images/host-ellie-puppet.jpg" alt="Host view"><br><sub><b>Host (Joel).</b> Ellie stands where the companion player is.</sub></td>
<td width="50%"><img src="docs/images/companion-view.jpg" alt="Companion view"><br><sub><b>Companion (Ellie).</b> You play as Ellie; the NPC in front stands in for the host.</sub></td>
</tr>
</table>

## Requirements

- A legitimate PC copy of **The Last of Us Part I**, version **1.1.3 (build 3817329)** on **both** PCs. Memory offsets are build-specific.
- Windows 10/11 x64.
- A way to reach each other over UDP: same LAN, or a gaming VPN such as **Tailscale**, **ZeroTier** or **Radmin VPN** (easiest — no port forwarding).

## Install

1. Download the latest **`TLOU-Coop-*.zip`** from [Releases](../../releases).
2. Close the game. Unzip anywhere.
3. Right-click **`INSTALAR.ps1` → Run with PowerShell**, then answer:
   - Joel (1) or Ellie (2)?
   - your friend's IP (LAN or VPN address)
   - UDP port (default `47601`, must match on both sides)
4. Allow the game through Windows Firewall on private networks if asked.

<details>
<summary>Manual install</summary>

Copy `winmm.dll`, `T1X.Coop.asi` and `T1X.Coop.ini` next to `tlou-i.exe`, then edit the `[Coop]` section:

```ini
[Coop]
PeerIP = 100.64.0.2   ; the OTHER player's IP
Port = 47601          ; same on both PCs
AutoStart = 1
Role = host           ; host = Joel, companion = Ellie
PuppetMode = 1        ; 1 = natural movement (AI on), 0 = teleport puppet (AI off)
```
To uninstall, delete those files (plus `T1X.Coop.log` and any `coop-*.track`).
</details>

## Play

1. Both players start the game. At the title screen open the developer menu with **Back + L3** (or **Ctrl + ~**).
2. **Tasks → Play Task** and both pick the **same chapter and task**.
3. Wait for the HUD to turn green. On the companion PC, let the game pause and switch you to Ellie — don't touch the controller for those ~10 seconds.

## How it works

```mermaid
flowchart LR
  subgraph A[PC 1 · host · Joel]
    PA[Player locator<br/>pos · rot · stance · health] --> NA[UDP sender]
    RA[UDP receiver] --> CA[Companion NPC<br/>npc-move-to]
  end
  subgraph B[PC 2 · companion · Ellie]
    PB[Player locator] --> NB[UDP sender]
    RB[UDP receiver] --> CB[Companion NPC<br/>npc-move-to]
  end
  NA -- "StatePacket v4 (96 B, ~60 Hz)" --> RB
  NB -- "StatePacket v4" --> RA
```

The mod is a single ASI plugin (`T1X.Coop.asi`) loaded by [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader). It enables the game's leftover developer menu, finds the player and the companion in memory, and calls the game's own script natives (`spawn-player`, `npc-move-to`, `get-player-health`, …) on the game thread. Everything is documented in **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)** — offsets, how characters are tracked even though the engine relocates them, the control protocol, and the reverse-engineering tooling.

## Roadmap

- [x] Inject, enable dev menu, drive the game with a virtual pad (no focus stealing)
- [x] Find and track the player and the companion across relocations and level loads
- [x] Peer link with trust-boundary checks; HUD; health
- [x] Companion player respawned as playable Ellie
- [x] Natural companion movement via `npc-move-to`
- [x] Installer, fake-peer end-to-end test
- [ ] **Companion crouch / aim / shoot sync** — the stance flag is already on the wire; making the NPC obey is the open problem
- [ ] Joel's model for the puppet on the companion PC (needs a male buddy archetype)
- [ ] Shared world state: enemies, deaths/checkpoints, pickups
- [ ] Chapters where the companion isn't Ellie (Tess, Bill, Henry…)
- [ ] Auto-follow the host's section

## Building from source

Requirements: Visual Studio 2022 Build Tools (MSVC x64), LLVM/clang-cl, CMake, Ninja.

```powershell
git clone --recursive https://github.com/alanaraujo-bit/tlou-coop.git
cd tlou-coop
.\build.cmd                 # -> out\bin\T1X.Coop\T1X.Coop.asi
$env:UAL_DLL = "C:\path\to\Ultimate-ASI-Loader\dinput8.dll"
.\tools\package.ps1         # -> dist\TLOU-Coop-*.zip
```

Dev loop (clone the repo inside the game folder, or set `$env:TLOU_DIR`):

```powershell
.\tools\restart-game.ps1                    # copy the ASI, restart the game
.\tools\play-task.ps1 -Chapter 3 -Task 8    # jump to a chapter via the dev menu
.\tools\coopctl.ps1 "ellie find"            # talk to the mod (UDP 127.0.0.1:47600)
.\tools\fakepeer.ps1 -Track ..\coop-x.track -Loop   # pretend to be the other PC
```

## Contributing

Reverse engineers, C++ devs, testers with a friend and two copies of the game — all welcome. Start with **[CONTRIBUTING.md](CONTRIBUTING.md)**; the open problems are listed in the roadmap above and in the issues.

## Credits

- **[illusion0001/Windows-Game-Patches](https://github.com/illusion0001/Windows-Game-Patches)** — `T1X.DebugFeatures`, the debug-menu restoration this mod is built on (MIT). Extended debug menu by infogram.
- **[ThirteenAG/Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader)** — plugin loader (MIT).
- [inipp](https://github.com/mcmtroffaes/inipp), [Ghidra](https://github.com/NationalSecurityAgency/ghidra), [Capstone](https://www.capstone-engine.org/).

## Disclaimer

Fan-made, non-commercial, and **not affiliated with or endorsed by Naughty Dog, Sony Interactive Entertainment or PlayStation**. *The Last of Us* is a trademark of Sony Interactive Entertainment. This repository contains no game code or assets; you need your own legitimate copy of the game. Mods can break saves or crash the game — back up your saves and use at your own risk.

<div align="center"><sub>Made with too many crash dumps and a lot of love for this game. ❤️</sub></div>
