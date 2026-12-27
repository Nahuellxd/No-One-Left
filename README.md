<div align="center">

🌐 **English** · [Español](README.es.md)

</div>

# No One Left

**Two-player co-op for the story of *The Last of Us Part II Remastered* (PC).**
One person plays Ellie and hosts; the other joins from their own PC and plays Dina. Each sees the other move, aim, shoot and
fight inside their own game, over a local network or a VPN.

> **Fork of [Awperati/tlou2-coop](https://github.com/Awperati/tlou2-coop).** The foundation of the mod (loader, network, bridge
> to the game) is by Awperati. This fork builds on it, focusing on Ellie + Dina and on both PCs seeing the same thing.
>
> **Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks**

| | |
|---|---|
| **Version** | 8.63 (27 Dec 2026) |
| **Status** | Experimental. Playable by two people, with bugs |
| **Game** | The Last of Us Part II Remastered, Windows, patch 1.6 (executable `687DF976`) |
| **Players** | 2, each with their own copy of the game |
| **Tested in** | Capitol Hill (Seattle Day 1). Only chapters where Dina is the companion |
| **Download** | [Full mod 8.63](downloads/No-One-Left-v8.63.zip) · [patch only](downloads/No-One-Left-v8.63-patch.zip) |

## Progress

What counts is where each thing has been seen. The last session with two people was with version 8; since then the work has been
tested in the real game by one person, with a stand-in Dina driven by the mod ([how to test alone](docs/SOLO.md)).

**✅ Seen in real games between two PCs**

- Connecting, reconnecting and the partner appearing.
- Smooth movement, with no visible teleporting.
- Backpack: opening, waiting and closing are visible on both PCs.
- Switching weapons, aiming in any direction and shooting.
- Throwables: quick and aimed throws land in the same place.

**🧪 Works in the real game with one person, not yet confirmed with two**

- Grabbing an enemy, shooting while holding them, stealth kills and melee combos. Some blows still do not visibly connect.
- Bandaging, reloading, vaulting, ladders and ropes (one at a time on each rope).
- Doors the partner opens.
- Downed and revive, tried so far with a practice fall: hold `E` for 5 seconds next to your partner.
- Glass that breaks on both sides, with its sound.
- Picking things up, with the game's own animation. Each player keeps their own items: nothing is taken from the other.
- Drawers and lockers: what your partner opens is open for you too, with its contents.
- Loading a save without freezing or closing the game.
- One single Dina, instead of the story's one plus the partner. For now only in the solo test, not with a second player.

**❔ Built, not seen working in the real game yet**

- Being downed by enemies in a real fight, new in 8.63.
- The same enemies, deaths and bodies on both PCs. Enemies think separately on each PC and the mod lines them up: they can make short jumps.

**⛔ Not yet**

- With two players, the story's own Dina still appears alongside the partner.
- Cutscenes, deaths and restarts with two players: not tested.
- Chapters without Dina and other companions.

Details for each version are in the [changelog](docs/CHANGELOG.md).

## Installation

Both players do the same, each on their own PC, with the game closed.

1. **Backup:** keep a copy of your saves. The partner can jump between sections to catch up with the host.
2. Download [No-One-Left-v8.63.zip](downloads/No-One-Left-v8.63.zip) and extract it.
3. Copy the `tlou2-coop` folder next to `tlou-ii.exe`:
   - whoever plays Ellie takes the one in `1-HOST-ELLIE`;
   - whoever plays Dina takes the one in `2-PARTNER-DINA`.
4. If you are not in the same house, connect to the same VPN (Radmin VPN, ZeroTier or Tailscale).

**Already have the mod?** [The patch](downloads/No-One-Left-v8.63-patch.zip) is enough: replace `coop.dll` inside `tlou2-coop`. Leave `coop.ini` alone.
Both PCs must have the same version.

## How to play

1. Start the game normally, **not** as administrator, windowed or borderless.
2. Open `tlou2-coop\coop_launcher.exe` and leave it open. It should say `attached`.
3. If Windows asks, allow the game on private networks. The host uses UDP port 47820.
4. The host loads their save and the partner loads the same chapter, as close as possible.
5. The other player appears on their own after a few seconds.

Keep the game in front: behind another window, the partner does not move properly.

| Key | What it does |
|---|---|
| Hold `T` (or *Back* on a controller) | Go to your partner |
| Hold `E` (or `Y`) for 5 s next to them | Pick up a downed partner |
| `F9` | Go to your partner's section |

If the partner can't find the host, they write the host's IP once in `tlou2-coop\coop.ini`, under `HostAddress`. The mod remembers it after that.

## If something goes wrong

| Problem | What to try in `coop.ini` (both players) |
|---|---|
| Closes when the partner appears | `FastStart = false` |
| Closes when a door opens | `Doors = false` |
| Closes when shooting | `ExactShots = false` |
| Closes when both fight the same enemy | `ShowPartnerHits = false` |
| Trouble when somebody is knocked down | `Downed = false` |
| Trouble when glass breaks | `Glass = false` |
| Trouble when picking up or opening containers | `PickupAnimation = false` |
| The partner runs badly | `Sprint = false` |
| I don't want their molotov to burn me | `FriendlyFlames = false` |

To report a bug, keep `tlou2-coop.log` from **both** PCs (it is next to `tlou-ii.exe`), the time, and what you were doing.
Logs include network addresses: do not post them publicly.

**Uninstall:** with the game closed, delete the `tlou2-coop` folder.

## Building

- **Windows:** `build.cmd`, with Visual Studio 2022 Build Tools (C++).
- **Linux:** `LLVM_MINGW=/path/to/llvm-mingw tools/build-win64-llvm.sh`. The published versions are built this way.
- To play, use `coop.ini` and `offsets.ini` from `config/two-pcs`: the ones in `config` have parts of the co-op switched off.

All 57 test programs pass in 8.63, with 2513 checks in the main one. They test the logic and the network, not the game.

| Folder | Contents |
|---|---|
| `src/core` | Game-free logic: network, movement, combat, throwables, backpack, doors, containers, downed |
| `src/mod` | `coop.dll`: the link with the game |
| `src/launcher`, `src/loader` | What loads the mod |
| `config` | Settings |
| `tests`, `tools` | Tests, network simulator and tools |
| `docs` | Changelog, technical notes and documents from the original project |
| `downloads` | The mod, ready to install |

## Licence and credits

- Original project: **[tlou2-coop](https://github.com/Awperati/tlou2-coop)**, Copyright (C) 2026 Awperati.
- **Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks** (GPL-3.0). Several parts are adapted from it: copying
  animations, downed and revive, glass and containers. This is a modified work, not Twelve Weeks, and its authors neither made nor endorse it.
- The exact parts, and the one check taken from [tlou2-no-return-coop](https://github.com/AlienEdam/tlou2-no-return-coop) by AlienEdam (GPL-3.0), are listed in [NOTICE](NOTICE).
- This fork has modified that code since December 2026 and is distributed, like the original, under the
  **[GNU GPL v3.0](LICENSE)**. Anyone who redistributes it must keep the source open and keep these notices.

Fan-made mod, not affiliated with Naughty Dog or Sony. It contains no game files: each player needs their own copy.
