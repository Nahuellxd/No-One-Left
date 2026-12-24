<div align="center">

🌐 **English** · [Español](README.es.md)

</div>

# No One Left

**Two-player co-op for the story of *The Last of Us Part II Remastered* (PC).**
One person plays Ellie and hosts; the other joins from their own PC and plays Dina. Each sees the other move, aim, shoot and
fight inside their own game, over a local network or a VPN.

> **Fork of [Awperati/tlou2-coop](https://github.com/Awperati/tlou2-coop).** The foundation of the mod (loader, network, bridge
> to the game) is by Awperati. This fork builds on it, focusing on Ellie + Dina and on both PCs seeing the same thing.

| | |
|---|---|
| **Version** | 8.1 (24 Dec 2026) |
| **Status** | Experimental. Playable by two people, with bugs |
| **Game** | The Last of Us Part II Remastered, Windows, patch 1.6 (executable `687DF976`) |
| **Players** | 2, each with their own copy of the game |
| **Tested in** | Capitol Hill (Seattle Day 1). Only chapters where Dina is the companion |
| **Download** | [Full mod 8.1](downloads/No-One-Left-v8.1.zip) · [patch only](downloads/No-One-Left-v8.1-patch.zip) |

## Progress

**✅ Seen in real games between two PCs**

- Connecting, reconnecting and the partner appearing.
- Smooth movement, with no visible teleporting.
- Backpack: opening, waiting and closing are visible on both PCs.
- Switching weapons, aiming in any direction and shooting.
- Throwables: quick and aimed throws land in the same place.
- Grabbing an enemy and shooting while holding them (seen on the partner's PC in version 8; the game closed afterwards).

**🧪 Built, not yet confirmed with two players**

- The game no longer closing after a grab (what 8.1 fixes).
- Full stealth kills, and blows that connect with the enemy the other player sees.
- The partner's visible bandaging, dodges and burns.
- Doors that open on both PCs.
- Bodies in the same place. The game itself removes some, even on the PC of whoever made the kill.

**⛔ Not yet**

- Items: what one player picks up does not disappear for the other.
- The story's own Dina still appears alongside the partner.
- Enemies think separately on each PC and the mod lines them up: they can make short jumps.
- Chapters without Dina, other companions, cutscenes and restarts with two players: not tested.

Details for each version are in the [changelog](docs/CHANGELOG.md).

## Installation

Both players do the same, each on their own PC, with the game closed.

1. **Backup:** keep a copy of your saves. The partner can jump between sections to catch up with the host.
2. Download [No-One-Left-v8.1.zip](downloads/No-One-Left-v8.1.zip) and extract it.
3. Copy the `tlou2-coop` folder next to `tlou-ii.exe`:
   - whoever plays Ellie takes the one in `1-HOST-ELLIE`;
   - whoever plays Dina takes the one in `2-PARTNER-DINA`.
4. If you are not in the same house, connect to the same VPN (Radmin VPN, ZeroTier or Tailscale).

**Already have the mod?** [The patch](downloads/No-One-Left-v8.1-patch.zip) is enough: replace `coop.dll` inside `tlou2-coop`. Leave `coop.ini` alone.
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
| `F9` | Go to your partner's section |

If the partner can't find the host, they write the host's IP once in `tlou2-coop\coop.ini`, under `HostAddress`. The mod remembers it after that.

## If something goes wrong

| Problem | What to try in `coop.ini` (both players) |
|---|---|
| Closes when the partner appears | `FastStart = false` |
| Closes when a door opens | `Doors = false` |
| Closes when shooting | `ExactShots = false` |
| Closes when both fight the same enemy | `ShowPartnerHits = false` |
| The partner runs badly | `Sprint = false` |
| I don't want their molotov to burn me | `FriendlyFlames = false` |

To report a bug, keep `tlou2-coop.log` from **both** PCs (it is next to `tlou-ii.exe`), the time, and what you were doing.
Logs include network addresses: do not post them publicly.

**Uninstall:** with the game closed, delete the `tlou2-coop` folder.

## Building

- **Windows:** `build.cmd`, with Visual Studio 2022 Build Tools (C++).
- **Linux:** `LLVM_MINGW=/path/to/llvm-mingw tools/build-win64-llvm.sh`. The published versions are built this way.
- To play, use `coop.ini` and `offsets.ini` from `config/two-pcs`: the ones in `config` have parts of the co-op switched off.

All 42 test programs pass in 8.1, with 2508 checks in the main one. They test the logic and the network, not the game.

| Folder | Contents |
|---|---|
| `src/core` | Game-free logic: network, movement, combat, throwables, backpack |
| `src/mod` | `coop.dll`: the link with the game |
| `src/launcher`, `src/loader` | What loads the mod |
| `config` | Settings |
| `tests`, `tools` | Tests, network simulator and tools |
| `docs` | Changelog, technical notes and documents from the original project |
| `downloads` | The mod, ready to install |

## Licence and credits

- Original project: **[tlou2-coop](https://github.com/Awperati/tlou2-coop)**, Copyright (C) 2026 Awperati.
- This fork has modified that code since December 2026 and is distributed, like the original, under the
  **[GNU GPL v3.0](LICENSE)**. Anyone who redistributes it must keep the source open and keep these notices.

Fan-made mod, not affiliated with Naughty Dog or Sony. It contains no game files: each player needs their own copy.
