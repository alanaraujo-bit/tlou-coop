<div align="center">

# TLOU Co-op

### Campaign co-op for *The Last of Us Part I* on PC — one of you is Joel, the other is Ellie.

[![Status](https://img.shields.io/badge/status-experimental%20v0.3-orange?style=for-the-badge)](#-3-next-steps)
[![Game](https://img.shields.io/badge/TLOU%20Part%20I-v1.1.3%20(build%203817329)-2e7d32?style=for-the-badge)](#requirements)
[![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078d4?style=for-the-badge&logo=windows)](#requirements)
[![License](https://img.shields.io/badge/license-MIT-blue?style=for-the-badge)](LICENSE)

**🇧🇷 [Leia em português](README.md)** · English version

<img src="docs/images/journey/02-now-host-annotated.jpg" alt="Joel in the alley while Ellie, driven by the second player over the network, walks beside him. Annotations point to the co-op HUD, the friend-controlled Ellie and the local player." width="100%">

<sub>Real in-game capture, Ultra settings. The Ellie on the right is a second human player on another PC.</sub>

</div>

---

*The Last of Us Part I* has never had a co-op campaign. This project is an open, community-driven attempt to add one — by reverse engineering the PC version and turning Ellie into a second human player.

<div align="center">
<img src="docs/images/journey/journey-timeline.png" alt="Project journey: where we started, where we are, next steps and the final goal" width="100%">
</div>

## 🕯️ 1. Where we started

<img src="docs/images/journey/01-before-solo.jpg" alt="The unmodified game: Joel and an AI-controlled Ellie" width="100%">

The game is strictly single-player. Ellie is a scripted AI companion that only the game controls.

When this started there was **nothing to build on**: no multiplayer code in the campaign (the engine's network layer exists, but no gameplay is ever replicated), no SDK or mod tools, game logic shipped as compiled scripts inside Oodle-compressed archives, and characters that the engine constantly moves around in memory. The first question wasn't *how* to do co-op — it was whether it was possible at all.

## 🎮 2. Where we are — v0.4

**Your friend plays as Ellie, on their own PC, in your game.**

<table>
<tr>
<td width="50%"><img src="docs/images/journey/02-now-host.jpg" alt="Host view"><br><sub><b>Host (Joel).</b> Ellie is wherever your friend actually is.</sub></td>
<td width="50%"><img src="docs/images/journey/03-now-companion.jpg" alt="Companion view"><br><sub><b>Companion (Ellie).</b> Your friend plays as Ellie; the character in front of them stands in for you.</sub></td>
</tr>
</table>

<div align="center">
<img src="docs/images/journey/ellie-follows.gif" alt="Ellie walking down the alley to where the remote player stands" width="80%">
<br><sub>Ellie moving to the remote player's position with her own navigation and walk/run animations — not a teleporting ghost. (<a href="docs/images/journey/ellie-follows.mp4">MP4</a>)</sub>
</div>

What works today:

| | |
|---|---|
| 🎭 **Two roles** | `host` plays Joel. `companion` is automatically respawned as the game's own playable Ellie (the game pauses ~10 s while it switches). |
| 🧍 **Natural puppet** | Ellie is steered with the game's own `npc-move-to`, so she paths, turns and changes gait like the real AI, matching your friend's speed. She teleports only if she falls more than 8 m behind. |
| 🧎 **Crouch together** | When your friend crouches, Ellie crouches where they are (the mod pins the NPC's crouched *demeanor*, which the AI rewrites every frame). |
| 🧟 **One world (v1)** | Enemies belong to the host: position, health and death go to the companion's PC; damage and kills the companion deals go back to the host. |
| 💀 **Shared deaths** | If one of you goes down, both restart at the checkpoint. |
| 🧭 **Follows the host** | If the companion stays ~15 s in a different section than the host, their game jumps to the host's section by itself. |
| 📡 **Lightweight netcode** | 96-byte UDP packets at ~60 Hz (position, rotation, stance, section, health) + an enemy list at 10 Hz. Packets from anyone but your partner are dropped. |
| 🟢 **Co-op HUD** | Connection, partner health, and warnings when you're in different sections or your partner is down. |
| 🧰 **Installer** | `INSTALAR.ps1` asks "Joel or Ellie?" and your friend's IP, then installs everything. |
| 🧪 **Testable alone** | A fake peer replays recorded movement over real UDP, so the whole network path can be tested on one PC. |

**The HUD**

| | |
|---|---|
| Connected | ![connected](docs/images/hud-connected.png) |
| Partner hurt | ![low health](docs/images/hud-low-health.png) |
| Waiting for partner | ![waiting](docs/images/hud-waiting.png) |
| Different section | ![different](docs/images/hud-different-task.png) |
| Partner down | ![down](docs/images/hud-partner-down.png) |

<details>
<summary><b>How we got here (milestones)</b></summary>

1. Read the game's archives (PSARC + Oodle) and found 4,800 compiled gameplay scripts.
2. Found a dormant network layer in the executable — but no replicated gameplay. Co-op had to be written from scratch.
3. Built on the community's debug-menu restoration to get an in-engine dev menu and chapter select.
4. Drove the game with a virtual gamepad without stealing window focus, so everything can be tested automatically.
5. Located the player, then Ellie — and solved the engine relocating characters in memory by tracking its process records.
6. Peer link over UDP; Ellie copies a remote player.
7. Turned Ellie's AI off for puppeting, then found a better way: the script native `npc-move-to`, which gives natural movement with the AI on.
8. Made the second player *become* Ellie using the game's own playable-Ellie path — only stable while paused.
9. HUD, health, installer, fake-peer end-to-end tests, Ultra-quality captures.

The full technical story is in **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.en.md)**.
</details>

## 🧭 3. Next steps

| Area | Status | What's left |
|---|---|---|
| Movement & navigation | ✅ Done | — |
| Network, HUD, health | ✅ Done | Real two-PC test sessions |
| Crouch | ✅ Done | — |
| **Aim / shoot on the puppet** | 🟡 Partial | Damage the companion deals already counts on the host (shared world). The Ellie NPC still won't draw her gun outside combat. |
| Joel's model on the companion PC | 🔴 Blocked | The female companion can't take Joel's model; needs a male companion archetype spawned in the level. |
| **Two Joels** (partner drives a real second Joel) | 🟡 Experimental | Spawn, separate controls, networking, aiming and shooting through the partner's camera work; torso pose, shotgun and lifecycle (restart/level change) are still open. |
| Shared enemies, deaths, checkpoints | 🟡 v1 | Enemy health, death and position + shared deaths. Missing: identical attack animations, items and doors. |
| Chapters with Tess, Bill, Henry… | 🟡 Partial | The puppet already uses the chapter's buddy (tested with Tess: walks and crouches). The companion still plays with Ellie's look. |
| Follow the host's section automatically | ✅ Done | Test in chapters with long cutscenes. |

Want to take one? See **[CONTRIBUTING.md](CONTRIBUTING.en.md)**.

## 🌉 4. The goal

<img src="docs/images/journey/04-goal-pittsburgh.jpg" alt="Joel overlooking Pittsburgh and the bridge: 'There's the bridge — that's our way out.'" width="100%">

> *"There's the bridge — that's our way out."*

The whole campaign, start to finish, with a friend. Every companion playable, one shared world — enemies, loot, deaths — and a co-op that feels like it shipped with the game. From Boston to Salt Lake City, together.

---

## Requirements

- A legitimate PC copy of **The Last of Us Part I**, version **1.1.3 (build 3817329)** on **both** PCs.
- Windows 10/11 x64.
- A UDP connection between you: same LAN, or a gaming VPN (**Tailscale**, **ZeroTier**, **Radmin VPN** — easiest, no port forwarding).

## Install

1. Download the latest **`TLOU-Coop-*.zip`** from [Releases](../../releases).
2. Close the game and unzip.
3. Right-click **`INSTALAR.ps1` → Run with PowerShell** and answer: Joel (1) or Ellie (2), your friend's IP, and the UDP port (default `47601`, same on both PCs).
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
EnemySync = 1         ; the host's enemies count on both PCs
SharedDeath = 1       ; if one goes down, both restart at the checkpoint
FollowHost = 1        ; companion jumps to the host's section by itself
```
To uninstall, delete those files (plus `T1X.Coop.log` and any `coop-*.track`).
</details>

## Play

1. Both start the game. At the title screen open the developer menu with **Back + L3** (or **Ctrl + ~**).
2. **Tasks → Play Task**, and both pick the **same chapter** (if the companion lands in a different section, their game moves to the host's section in ~15 s).
3. Wait for the HUD to turn green. On the companion PC, let the game pause and switch to Ellie — don't touch the controller for ~10 seconds.

## How it works

```mermaid
flowchart LR
  subgraph A[PC 1 · host · Joel]
    PA[Player state<br/>pos · rot · stance · health] --> NA[UDP sender]
    RA[UDP receiver] --> CA[Companion NPC<br/>npc-move-to]
  end
  subgraph B[PC 2 · companion · Ellie]
    PB[Player state] --> NB[UDP sender]
    RB[UDP receiver] --> CB[Companion NPC<br/>npc-move-to]
  end
  NA -- "StatePacket v5 (96 B, ~60 Hz) + enemies (10 Hz)" --> RB
  NB -- "StatePacket v5 + damage/kills" --> RA
```

A single ASI plugin (`T1X.Coop.asi`), loaded by [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), restores the developer menu, tracks the player and the companion in memory, and calls the game's own script natives (`spawn-player`, `npc-move-to`, `get-player-health`, …) on the game thread. Offsets, protocols and tooling: **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.en.md)**.

## Building from source

Requires Visual Studio 2022 Build Tools (MSVC x64), LLVM/clang-cl, CMake and Ninja.

```powershell
git clone --recursive https://github.com/alanaraujo-bit/tlou-coop.git
cd tlou-coop
.\build.cmd                 # -> out\bin\T1X.Coop\T1X.Coop.asi
$env:UAL_DLL = "C:\path\to\Ultimate-ASI-Loader\dinput8.dll"
.\tools\package.ps1         # -> dist\TLOU-Coop-*.zip
```

Dev loop (clone inside the game folder, or set `$env:TLOU_DIR`): see **[tools/README.md](tools/README.en.md)**.

## Contributing

Reverse engineers, C++ developers, and anyone with a friend and two copies of the game — all welcome. Start with **[CONTRIBUTING.md](CONTRIBUTING.en.md)**.

## Credits

- **[illusion0001/Windows-Game-Patches](https://github.com/illusion0001/Windows-Game-Patches)** — `T1X.DebugFeatures`, the debug-menu restoration this mod builds on (MIT). Extended debug menu by infogram.
- **[ThirteenAG/Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader)** — plugin loader (MIT).
- [inipp](https://github.com/mcmtroffaes/inipp), [Ghidra](https://github.com/NationalSecurityAgency/ghidra), [Capstone](https://www.capstone-engine.org/).

## Disclaimer

Fan-made and non-commercial. **Not affiliated with or endorsed by Naughty Dog, Sony Interactive Entertainment or PlayStation.** *The Last of Us* is a trademark of Sony Interactive Entertainment; screenshots are of the game running with this mod and are used to document the project. This repository contains no game code or assets — you need your own legitimate copy. Mods can break saves or crash the game: back up your saves and use at your own risk.

<div align="center"><sub>Built with a lot of crash dumps and a lot of love for this game. ❤️</sub></div>
