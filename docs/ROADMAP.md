# Roadmap

What has shipped so far and what's being considered next. Nothing here is a promise; ideas and bug reports are welcome on [GitHub Issues](https://github.com/CBOC-Vita-Lab/melee-hd/issues).

This roadmap covers the PS Vita & PS TV port only. The upstream [melee-pc](https://github.com/999sian/melee-pc) and [doldecomp/melee](https://github.com/doldecomp/melee) projects keep their own plans.

## Shipped In 1.0

- Native PS Vita & PS TV play of the full NTSC-U 1.02 game at `960×544` with `2×` anti-aliasing, live Edge Smoothing and true widescreen.
- Display-locked game speed (late pictures are skipped, never the game's ticks) and Auto 60, which never changes resolution.
- Prebuilt shaders in the VPK, plus background compilation for unseen effect and item shaders.
- HD Settings with full button remapping, GameCube stick tuning, UCF, Frozen Stadium, Unlock All, C-Stick in 1P and Reverb.
- Online (Ranked best-of-three, rooms, connect codes, friends, relay), Same Wi-Fi with Direct IP and room codes, Nearby (experimental) and four-pad PS TV play.
- Crash-safe saves, `.gci` import and export between Vitas, sleep and resume recovery, keep-awake, LiveArea art from your disc, and experimental HD texture packs.

## Shipped In 1.1

- Touch in the menus, the character and stage select and the results; the READY TO FIGHT bar in the one-player character selects.

## Shipped In 1.2

- The direct `sceGxm` renderer, Short Hop / Full Hop / Light Shield and other control options, Online Delay, and drop-in mods.
- **Apply & Restart** for the display settings that need a relaunch.
- Direct `.dds` HD textures; textures larger than the Vita can hold are scaled down.

## Shipped In 1.4

- The game's own music and effects balance (**Options → Sound**) now holds from one track to the next.
- Every friend request is listed, and blocked players have their own tab with **Unblock**.

## Next Candidates

- **Hardware matrix:** stock 444 MHz measurements, multi-console Same Wi-Fi, Nearby and 3–4 player online tests, relay tests, four-pad PS TV with analog triggers, and long sleep/resume runs.
- **Reconnect after sleep:** carry on with a networked match when a Vita comes back from sleep or a longer Wi-Fi drop, instead of ending it.
- **Dolphin save compatibility:** import and export `.gci` files that Dolphin and the GameCube can read.
- **Slippi-compatible `.slp` replays** saved under `ux0:data/melee-hd/replays/`.
- **HD texture packs:** a cache cleaner.
- **More headroom:** more renderer work for the busiest Fountain of Dreams scenes.

## Longer Term

- **1v1 rollback netcode:** measure whether full-state snapshots fit the Vita's memory and time budget.
- **Training helpers:** frame advance, input display and hitbox view.
