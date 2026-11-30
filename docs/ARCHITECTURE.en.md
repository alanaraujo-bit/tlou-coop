# Architecture & reverse-engineering notes

🇧🇷 [Versão em português](ARCHITECTURE.md)

Everything here targets **The Last of Us Part I PC v1.1.3, build 3817329** (`tlou-i.exe`). Offsets will move with game updates; patterns from `patterns.hpp` are resolved at runtime, but the hard-coded RVAs listed below are not.

## Big picture

```
tlou-i.exe
 └─ winmm.dll (Ultimate ASI Loader) ─ loads ─ T1X.Coop.asi
      ├─ dllmain.cpp / code_caves.cpp / dmenu.cpp   ← T1X.DebugFeatures base (dev menu, player pointer, text drawing)
      └─ coop.cpp                                    ← everything co-op
           ├─ input:   XInput hook (virtual pad), GetForegroundWindow hook (focus), raw-input fixups
           ├─ tracking: player pointer, companion record slot, actor-heap scanner
           ├─ puppet:  npc-move-to steering (mode 1) / locator writes + AI gate (mode 0)
           ├─ peer:    UDP StatePacket v5 + world packets, trust checks, HUD status line
           ├─ natives: script-manager lookups, game-thread job queue
           └─ control: UDP 127.0.0.1:47600 text protocol for tooling
```

**Golden rule:** the mod must never raise an access violation. The game's crash reporter catches SEH faults before any `__except` in the mod, so every inspection of game memory goes through `ReadProcessMemory`/`WriteProcessMemory` on our own process (`SafeRead`), which fails cleanly.

**Second rule:** anything that touches the script manager or calls natives runs on the game thread. `Tick()` runs inside the game's per-frame `XInputGetState(0)` poll; control commands that need the game thread are queued (`RunOnGameThread`) and answered from `Tick()`.

## Input without stealing focus

- `XInputGetState` / `XInputGetCapabilities` / `XInputGetStateEx` are imported **by ordinal** (2 / 4 / 100) from `XINPUT1_4.dll`; the IAT entries are patched. A virtual pad 0 is reported as connected so the game keeps polling it.
- The game ignores input when it thinks it's unfocused. `GetForegroundWindow` is hooked to return the game window, so tooling (and the companion's automatic dev-menu presses) work while the user is on another monitor.
- Injected keyboard input is ignored by the game; everything is driven through the virtual pad.

## Tracking characters

| What | How |
|---|---|
| Player | Hook in the handle resolver (`PlayerPtr` pattern, `cmp [rcx+0x98],edx`) records the player object. |
| Locator | `+0x1b0` position (float3), `+0x1c0` rotation quaternion. BoundFrame at `+0x180` (0x50 bytes). |
| Process id | `+0x98` |
| Crouched | `+0x4a38` (1 when crouched) — also `player-is-crouched?` native |
| Companion class | Ellie buddy vtable RVA `0x2cf7248` |
| `Npc::Update` | RVA `0x140c1e8` (gated for the companion in puppet mode 0) |
| `Buddy::Init` | RVA `0x146d2cc` |

Characters **relocate in memory** (the engine compacts its actor heap). The stable handle is the engine's process record: a slot holding the current object pointer twice (`slot`, `slot+8`), with an exe vtable 0x38 bytes before it. `FindEllieSlot()` scans the actor heap for such pairs pointing at an object with the companion vtable; `EllieAddr()` dereferences and validates it every frame. After the player respawns (e.g. as Ellie) the player can live in another allocation, so the scanner remembers the actor-heap allocation and falls back to a full sweep.

## Playing as Ellie

The game's own playable-Ellie path is a look-override respawn:

1. Pre-load Ellie-player actor packages (`t1x-ellie-skel`, `t1x-anim-ellie-player`, …) with `LoadActorByName`.
2. Override the player look id with `t1x-ellie-costume-01` (the `ReadCurrentLookID` hook).
3. Call the native `spawn-player` — **only while the game is paused** (dev menu open). An unpaused respawn crashes inside the camera / look-at HUD update.

`Role = companion` automates this ~8 s after a level loads.

## Puppet

- **Mode 1 (default):** AI stays on. Every 250 ms the mod calls `npc-move-to(npc, BoundFrame*, speed, int, symbol, bool, bool, symbol)` towards the remote position. Speed index follows the remote velocity (0 ≈ 1.2 m/s walk, 1 ≈ 1.6 m/s, 2 ≈ 2.3 m/s run). Drift > 8 m teleports by writing the locator.
- **Mode 0:** `Npc::Update` is skipped for the companion (gate on `rcx == companion`) and the locator is written every frame. Animation still reacts to motion, but she can't path or react.

A world-space BoundFrame is `{0x7fcccccc, 0x7fcccccc, …, +0x2c = 1.0f, +0x30 = position, +0x40 = quaternion}`.

## Companion crouch

The NPC demeanor controller lives at `npc+0x1d18 → [+8] → [0]` (vtable RVA `0x30b1f30`). Its vfunc `0x218` is `SetDemeanor(idx)`: it stores the index at `+0x78` (unless byte `+0x8e` is set). The NPC audio code treats **demeanor 3 as crouched** (`npc-crouch` sound), and on screen she really crouches. The buddy AI re-requests its own demeanor every frame, so the mod hooks `SetDemeanor` (RVA `0x150cbb4`) and substitutes 3 while the partner crouches; when they stand (or disappear) the override is dropped and the AI decides again. Command: `dem <0-5|off>`.

## NPC census

Every character has a process record (two equal pointers + a `0x7f…` header at `slot-0x40`). The census scans the actor heap for those pairs and keeps objects whose `+0x1d18` points at a controller with vtable `0x3092bf8` (NPC controller class). Each NPC's script name comes from vfunc `0x28` (e.g. `ellie`, `npc-huse-fist-1`) — names come from spawners, so they match on both PCs. It runs on a thread every 2 s; names are resolved on the game thread. The companion is found by name, which also works when her class changes between chapters. Command: `npcs`.

## Shared world (v1)

- **Host** (10 Hz): sends every NPC except the companion — name SID, position, rotation, health (`get-character-health`), dead flag. Packet `kind 2`, up to 32 entries of 40 bytes.
- **Companion**: matches each entry to the local NPC with the same name. Host dead → `npc-kill`. Local health higher → `set-object-health(npc, float)`. Local health lower (the companion hit it) → sends a `kind 3` report (SID, health, dead) and waits for the host to confirm. Drift over 3 m → writes the locator.
- **Host** applies reports: `npc-kill`, or `set-object-health` when the reported health is lower.

Commands: `world [on|off] [host|companion] [follow|nofollow] [death|nodeath]`. Tool: `tools/fakeworld.ps1` plays the other PC.

## Tasks and session rules

- The task manager (RVA `0x471ce10`) hashes modules; module `[[+8]]` → sorted table `{count, keys*, values*}` of groups; group `[+0x28]` → same table of nodes; node `+0` name, `+8` key, `+0x28` task symbol (= `SID("<chapter>-<name>")`, same as `task-get-current-symbol`).
- `task-play-debug!(group, key, continue)` loads any task (what the Play Task menu does). Command: `taskfind <sid> [list]`.
- **Follow the host:** if the companion stays 15 s in a different section than the host, it finds the host's task node and calls `task-play-debug!`.
- **Shared death:** the state packet carries `bit1 = dead`. When the partner goes down, the other side calls `RestartCheckpointInternal(0,0)` (works unpaused).
- After triggering a reload the mod stays 10 s without natives or NPC writes, until a new player object exists.
## Two Joels (real second player) — experimental

Idea: instead of an NPC, the partner drives a **second real Player object**.

- **Spawn:** `spawn-player` kills the current player (call at RVA `0x19dc172`) before creating the new one; the mod skips that call during the spawn (`become2`). Both Players stay alive and animated, unpaused. The player's process record moves to the new object; the old one becomes the second Joel (identified by its id at `+0x98`, which survives relocation).
- **Separate input:** XInput goes through `ProcessPad(device, Pad)` (RVA `0x21fc748`); `JoypadInput_XInput::Update` (RVA `0x21fc45c`) picks the active device and the backend processes it into `PA` (RVA `0x81e6f10`, 0x540 bytes). `UpdateJoypad(joy, pad, idx)` (RVA `0x2026478`) feeds the joypads at `J+0x540+k*0x2430` (`J = [RVA 0x6426188]`). Each Player picks its joypad through the int at `Player+0x554c` (2 = gameplay). The mod processes pad 1 into a private buffer, feeds joypad `k=4` from it and points the second Joel at `k=4` (per-frame Player hook, slot `0x80`, RVA `0x180aca0`). Verified: each pad moves only its own Joel; crouch is separate.
- **Network:** packet `kind 4` = the active device's `PA` (controller **or** keyboard) + camera yaw. The receiver rotates the left stick into its own camera frame, feeds the second Joel's joypad and snaps him to the partner's real position when he drifts over 2 m. `SecondPlayer = joel` in the `.ini` spawns the second Joel ~8 s after each load. Test: `tools/fakejoel.ps1` records the game's packets and plays them back as the partner — the second Joel replays the path.
- **Drift correction by steering:** teleporting a record-less Player crashes and locator writes do not stick (the controller pulls him back), so when the second Joel is more than 0.75 m off the partner's real position the mod biases his stick toward it (calibrated signs: `joel2 steer -1 -1`). The remote stick is rotated by `R(local yaw − remote yaw)`; verified with the camera turned ~87°.
- **Health:** the second Joel never dies locally (health component at `Player+0x708`: vfunc `0xb8` get, `0x58` set; kept at max).
- **Aim:** the local camera zoom and the ~30 m drag came from `Player::GunMove::UpdateCamera` (RVA `0x18d67fc`) running for the second Joel with player index 0 (`Player+0x5d18`, the same on both). The mod skips it for him: he now really aims without touching the local camera. Forcing `Player+0x5d18 = 1` crashes (index-1 per-player tables are uninitialised). Spawning as player 1 (`become2 idx1`) does not work: `TrySpawnPlayerAtContinue`'s `edx` is not the player index and that path needs a `DC::Continue`.
- **Shooting (packet v6):** a shot uses the Player's own reticle ray, `GetReticleRay` (RVA `0x199b9bc`, `*(rcx) = Player`; out `+0` valid, `+0x10` origin, `+0x20` direction). The mod samples it while the local Joel aims and sends it in the `kind 4` packet (origin + direction, zero = not aiming) with a running count of real shots. For the second Joel the ray is replaced by the partner's and auto-aim (`PlayerAimController::GetAutoAimPoint` RVA `0x181752c`) is off. Replicated R2 never reaches his fire queue (an injected R2 does not fire the local Joel either: the `fire-press` command never triggers), so shots travel as events: a byte stub at the weapon ray builder (RVA `0x1db86a0`, 8 arguments, `rdx` = Player) counts the shots of every Player except the second Joel; the receiver calls the fire-queue enqueue `PlayerFireController` slot `+0x48` (RVA `0x18bd4b0`, `(pfc, 0)`, like the native `player-fire-weapon-at-reticle`) on his controller (`Player+0x30a0`) once per new shot. Verified with `fakejoel.ps1`: 2 recorded shots → the second Joel fires twice with the remote ray, local ammo untouched. R2 stays stripped from the replicated pad. **Damage:** each PC simulates both Joels' shots; health reports are absolute values and the host only applies lower ones, so nothing is counted twice (a "phantom" hit is possible when the simulations diverge). The second Joel's torso pose and the shotgun (`FireArgs+0x130` locator = local camera) do not use the remote camera yet.
- **Lifecycle (open):** the second Joel survives checkpoint restarts and task jumps (left at his old position). Killing him (`0x1ef1830`, even at the `CompactProcessMemory` safe point, RVA `0x1f4fa84`) crashes inside `CameraControlStrafe::UpdateCameraAssist`: without a process record he is not removed from internal lists. Swapping the player record between the objects also crashes.
- **Crash log:** a first-chance exception handler writes the unwound stack of access violations to `T1X.Coop.crash.txt`.

## Script natives

`ScriptManager_LookupClass(SID(name), 0)` returns an entry whose `+8` is a native `void fn(uint64_t* ret, uint32_t argc, uint64_t* argv)`. Arguments are 8-byte slots: SIDs (`StringId64`), integers, floats in the low 32 bits, or pointers. Useful ones found so far:

| Native | Notes |
|---|---|
| `spawn-player` | `(ret, 2, &0, &0)`; paused only |
| `npc-move-to` | see puppet; returns 1 on success |
| `npc-set-demeanor` | `(npc, demeanorIndex, force)` — Ellie has 6 demeanors; none is a verified crouch |
| `get-player-health` | returns an int |
| `player-is-crouched?`, `character-is-crouched?` | the latter never reports the companion as crouched |
| `task-get-current-symbol` | SID of the current task |
| ⚠️ `get-player-max-health` | crashed when called with no args |
| ⚠️ `npc-draw-firearm` | crashes (script stub shared with `npc-draw-long-gun`) |
| `npc-give-weapon` | `(npc, weapon, int, bool)`; the player's pistol is `t1x-pistol-9mm`; Ellie starts with `t1x-switchblade` |
| `get-character-health`, `set-object-health`, `npc-kill` | health (int), health (float), kill — used by the shared world |
| `task-play-debug!` | `(group, key, continue)` — see Tasks |
| `task-play-debug!` | returns 1 but does nothing in-game |

The `call` control command runs any native: `call npc-move-to s:ellie p:x,y,z i:1 i:0 s:none i:0 i:0 i:0`. Enable the engine's debug console (`bShowDebugConsole = true`) to get its script errors in `T1X.Coop.console.log` — that's how argument lists were discovered.

## Network

`StatePacket` (packed, 96 bytes, `kind 1`): `magic 'TLCO'`, `version 5`, `kind`, `seq`, `pos[3]`, `rot[4]`, `flags` (bit0 crouched, bit1 dead), `task[48]` (display-only, sanitised), `health`. Receiver checks: exact size, source IP == configured peer, magic, version, finite and sane position, unit-length quaternion. Latest sequence wins; stale after 500 ms. Other sizes are the shared-world packets (`kind 2` enemies, `kind 3` reports), validated separately (count, floats, health range).

## Control protocol (tooling)

Text over UDP `127.0.0.1:47600` (loopback only). Highlights:

| Command | |
|---|---|
| `ping`, `pos`, `base` | sanity |
| `pad <hexbtn> lx ly rx ry lt rt ms` | virtual pad |
| `ellie find` / `ellie` | locate / show companion |
| `net start <ip> <port> [localport]`, `net` | peer link |
| `puppet [0|1] [crouch on|off]` | puppet mode |
| `rec start|stop|save <n>`, `play <n> [loop]` | record/replay the local player |
| `becomeellie`, `become <look>` | respawn as Ellie (sequenced, paused) |
| `call <native> args…`, `native? <names…>` | natives |
| `readf/readq/writef/writeq`, `snap/diff`, `tri`, `refs`, `findnear`, `vtfunc`, `chars`, `qfind` | memory research |
| `label <text>` | big on-screen label |
| `dem <0-5|off>`, `npcs`, `world …`, `taskfind <sid> [list]` | companion demeanor, NPC census, shared world/rules, task lookup |

## Tooling (`tools/`)

- `coopctl.ps1` — send one control command. `pad.ps1` — pad macros. `restart-game.ps1`, `play-task.ps1` — dev loop.
- `fakepeer.ps1` — replays a recorded track as a second PC over real UDP (`net start 127.0.0.1 47601 47602` on the game side). `-Static x,y,z`, `-Health`, `-Task` for staging.
- `capture-burst.ps1` — screen frames for GIFs.
- `re/` — `disasm.py`, `strxref.py`, `dispxref.py`, `vtfind.py`, `memscan.py`, Ghidra headless scripts and `decomp.ps1` (stdin **must** be redirected from a file or the JVM dies when the decompiler starts).

## Open problems

1. **Ellie NPC aim/shoot.** The companion's damage already reaches the host through the shared world, but the buddy won't draw her gun outside combat: `npc-weapon-up`, `npc-aim-at-point` and `npc-fire-once-at-position` have no visible effect on her.
2. **Joel model for the puppet.** Forcing Joel's look onto the female buddy makes her spawn fail (skeleton/archetype mismatch). Needs a male buddy archetype spawned in the level.
3. **Shared world v2.** Enemy attack animations are local on each PC (only position/health/death sync); pickups, doors and encounter scripts are still per-PC.
4. **Real two-PC test.** Everything was validated on one PC with the fake partner (`fakepeer.ps1`, `fakeworld.ps1`).
