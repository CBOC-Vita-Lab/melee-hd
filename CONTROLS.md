# Controls and HD Settings

Every button and stick setting can be changed in **Options → HD SETTINGS → CONTROLS**, or mid-match: pause and press **SELECT**.

## Default Buttons

| GameCube | Handheld PS Vita | PS TV (DualShock 3 / 4) |
| --- | --- | --- |
| **Control Stick** | Left stick | Left stick |
| **C-Stick** | Right stick | Right stick |
| **A** (attack) | **Square** | Cross |
| **B** (special) | Circle | Circle |
| **X / Y** (jump) | **Cross** / Triangle | Square / Triangle |
| **R** (shield) | R | **R2**, analog: press gently for a light shield, all the way for a full shield |
| **L** (shield) | SELECT | **L2**, analog like R2 |
| **Z** (grab) | **L** | **R1** |
| **Light shield** | Not set (add it in Button Layout) | **L1** (hold) |
| **START** (pause) | START | START |
| **HD Settings** | Pause, then tap SELECT | Pause, then SELECT (any controller) |
| **Menus** | Cross confirms, Circle goes back | Cross confirms, Circle goes back |
| **D-pad (in match)** | Taunt (`D-Up`) / GC D-pad (remappable) | Taunt (`D-Up`) / GC D-pad (remappable) |
| **Rear touch (4 zones), L3, R3** | Not set | Not set |

- **Handheld Default** is laid out like PlayStation All-Stars: Square attacks, Circle does specials, Cross and Triangle jump, R shields and L grabs. One shield is all you need; the GameCube's second shield sits on SELECT, and the **L/R twin rule** lets you unbind SELECT to free it for another action (or keep it purely for Pause → HD Settings).
- **Menus always use Cross and Circle** on a handheld: Cross confirms and Circle goes back in every menu, on the character and stage select, and in HD Settings (also over a paused match). Your layout takes over when the match starts, and the on-screen button hints follow along.
- **In Event Match, Home-Run Contest and Multi-Man Melee**, Retry in the pause menu is Grab (Z): **L** on the Default layout. When Grab is on L or R, the retry happens as you let the button go, so that L + R + START can quit. (On **Classic**, SELECT is Grab, so open HD Settings with **L + R + SELECT** there.)
- **Quit a paused match** on handheld or PS TV: hold **L + R** (or **L1 + R1** / **L2 + R2** on DualShock 3/4) and press **START**. This uses the physical shoulders whatever your layout or trigger mode is (holding Cross as well is fine), so you can never get stuck even with one shield unbound or **Analog Only** triggers. If you were holding both shoulders when you paused, let one go first. The GameCube chord **L + R + A + START**, following your layout, also works.
- **The touch screen works in the menus** (handheld only): see [Touch in menus](#touch-in-menus).
- **Controls in a muddle?** Hold **START + SELECT** for about half a second while the game starts to put the buttons back to their defaults. The game tells you when it has.
- **Menu tabs:** on PS TV, **L1** and **R1** switch tabs in the menus (the tab icons show L1 / R1).
- **Frame Rate 30:** your buttons are still read 60 times a second, so quick taps aren't lost.

### Touch in menus

On a handheld you can tap your way from the title screen into a match:

- **Menus:** tap an entry to open it. Tap the page's name at the top left to go back.
- **Rules and HD Settings:** tap a setting's name to select it, or its value to change it. The tabs and the button prompts at the bottom work too.
- **Character select:** tap a fighter to pick it. To choose a computer player's fighter, tap its token or its picture first, then the fighter. The HMN/CPU labels, the CPU level, the Stock and Level arrows, the rules at the top, Melee/Team Battle and BACK all answer to a tap.
- **Ready to fight?** Tap the **READY TO FIGHT / PRESS START** bar, or press START.
- **Stage select:** tap a stage.
- **Results and notices:** tap anywhere to continue.

Matches are played with the buttons and sticks. A few screens still need the buttons too: see [Known Issues](KNOWN-ISSUES.md). To switch touch off, use **HD Settings → Controls → Touch in Menus**.

### Items

Stand next to an item and press **A** (**Square** on a handheld) to pick it up, then **A** again to throw it; hold a direction to aim. That goes for barrels and crates too. Swords, bats and blasters are used with **A**, and **Z** (**L** on a handheld) drops or throws whatever you hold.

### Layout presets and custom bindings

In **Button Layout**, press **Triangle** to open the presets. Each one shows a live preview of the layout; press **Cross** to apply it.

- **Handheld:** **Default**, **Classic** (the GameCube-style layout: Cross attacks, Square and Triangle jump, L and R shield, SELECT grabs), **Competitive** (Classic with R as Grab, L and SELECT as the shields) and **Rear Grab** (Classic with Grab on the rear right zones `REAR TR` + `REAR BR`, leaving SELECT free).
- **PS TV:** **Default** and **Swapped Face**.

**Per-port layouts on PS TV (and multi-pad handheld):** Button Layout stores **four independent slots** (`P1`–`P4`). Use **L1 / R1** in Button Layout to switch between ports, so each player on the couch can pick their own preset or custom bindings.

**Flexible binding rules:**

- **L/R and X/Y twin rules:** You only need at least one jump (`X` or `Y`) and at least one shield (`L` or `R`), alongside `A`, `B`, `Z` and `START`. That means you can clear the second shield (`SELECT` on Handheld Default) or second jump to free a button for another action.
- **Duplicate bindings:** Multiple physical buttons can be bound to the same action (for example, binding both `REAR TR` and `REAR BR` to Grab).
- **Remappable D-pad in matches:** `D-Up`, `D-Down`, `D-Left` and `D-Right` default to Taunt / GameCube D-pad, and can be remapped to any match action while menus keep standard D-pad navigation.
- **4-zone rear touch (handheld):** The rear touch pad splits into four quadrants (`REAR TL`, `REAR TR`, `REAR BL`, `REAR BR`) — ideal for finger taps or Hori L2/R2/L3/R3 grips. Rear touch starts unbound and is not polled unless you bind a zone; edge margins filter accidental grip touches, and **Rear Touch Speed** tunes the debounce (`Fast 1f`, `Balanced 2f`, `Safe 3f`).

### Optional actions & Smash helpers

All of these are built as pure controller inputs and are **100% online-safe** (except **Tap Jump** and **Right Stick Tilt**, which are offline-only and automatically revert to Melee standard online):

- **Light Shield:** Holds an analog light shield while pressed, at the strength set by **Light Shield** (`1–10`, default `4`). On DualShock 3/4, a soft **L2** or **R2** pull does the same thing.
- **Light Shield Mod (`L-SHIELD MOD`):** Hold alongside `L` or `R` to turn a hard digital shield into an analog light shield without needing a separate shield finger.
- **Short Hop:** One-button short-hop macro — emits a 1-tick jump press on rising edge and releases cleanly for every fighter's jumpsquat.
- **Full Hop:** One-button full-hop macro — holds jump for 9 ticks on rising edge for reliable full hops even on Bowser's 8-frame jumpsquat.
- **Shield + Jump Grab** *(HD Settings → Controls)*: Pressing Shield (`L`/`R`) + Jump (`X`/`Y`) together triggers **Grab** or a 1-frame **JC Grab** (`Off` / `Grab` / `JC Grab`), while preserving wavedashing and out-of-shield jumps.
- **Tap Jump** *(offline only)*: Turn **Off** to stop upward Left Stick tilts from jumping in offline modes. Automatically forced **On** online.
- **Right Stick** *(offline only)*: Switch grounded right-stick inputs between **Smash** (default) and **Tilt** (aerials in the air always stay aerials). Automatically forced to **Smash** online.

### Live Stick & Trigger Visualizer

While highlighting any stick or trigger setting in **HD Settings → Controls**, a **Live Visualizer** appears on the right side of the screen. Move your left stick, right stick or analog triggers to watch raw vs. mapped GameCube coordinates, deadzone, octagonal gate, diagonal notches, and L2/R2 hard-press click points update in real time.

---

## HD Settings

Open **Options → HD SETTINGS** in the main menu, or pause any offline match and press **SELECT**. Move between pages with L and R. When you change a setting marked *restart*, an **Apply & Restart** row appears on the Display page (or press **START** twice from any page) for a safe 2-step restart that flushes your settings and relaunches automatically. Rules, camera zoom, Tap Jump, Right Stick Tilt and Online Delay are locked during online matches; rooms use the room's rules for everyone.

### Display

| Setting | Choices | Default | What it does |
| --- | --- | --- | --- |
| **Performance Mode** *(restart)* | Auto 60, Max Quality, Low Latency | Auto 60 | **Auto 60** (recommended) keeps the full `960×544` picture with `4×` hardware MSAA, and `2×` on stages where `4×` would cost the 60 FPS. In the busiest moments it skips showing a picture to keep the game at full speed. **Max Quality** keeps every effect on and uses `4×` MSAA unless you've picked an Anti-Aliasing level yourself (Restore Defaults brings `4×` back); it holds on to `4×` for longer than Auto 60 does, also when a stage can't reach 60 FPS either way. **Low Latency** turns anti-aliasing and Edge Smoothing off for the least input lag. |
| **Frame Rate** | Auto, 60 FPS, 30 FPS | Auto | **Auto** runs uncapped 60 FPS with a 500 MHz overclock and the fourth core; on stock 444 MHz / 3-core consoles it runs at 60 FPS on light/medium stages and 1v1, dropping smoothly to 30 FPS (two game steps per picture) on heavy 4-player stages. Choose **60 FPS** or **30 FPS** to override. Applies live. Online, each console keeps its own setting. |
| **Widescreen** | Standard, Wide, Wide + HUD | Wide + HUD | **Standard** is Melee's 4:3 picture and off-screen limits. **Wide** fills the screen across every mode, menu, results screen, cutscene and movie; **Wide + HUD** also moves the damage meters to the corners. Offline, the wide modes widen the off-screen bubble and boundary to match what you see. |
| **Camera Zoom** | 85% (Wide) – 135% (Closest) in 5% steps | 100% (Default) | Zooms the gameplay camera in or out live — great for bringing single-player stages and side-scrollers closer on the Vita screen while keeping authentic off-screen damage rules. Offline only (locked to 100% online). |
| **Edge Smoothing** | 0–10 | 6 | On Direct-`sceGxm`, active when **Anti-Aliasing** is set to **Off** (smooths jagged edges live; `0` is off). When Anti-Aliasing is **2×** or **4×**, hardware MSAA resolves in-tile directly to the display (0 ms display pass) and Edge Smoothing is shown as disabled (`OFF (MSAA)`). |
| **Anti-Aliasing** *(restart)* | Off (1×), 2×, 4× | 4× | Hardware in-tile MSAA (`4×` is the default; on Auto 60, a stage where it would cost the 60 FPS goes on at `2×`, and the game remembers that). Pick `2×` to keep it at `2×` everywhere. With HD texture packs the default is `2×`, because they need the memory. With **2×** or **4×**, MSAA resolves directly to the display (0 ms display pass) and Edge Smoothing is disabled (`OFF (MSAA)`). Off in Low Latency. |
| **Texture Sharpness** *(restart)* | Standard, High | Standard | Hardware anisotropic filtering that keeps floors and walls sharp at a slant. |
| **Frame-Time Display** | Off, On | Off | Shows the frame rate and frame time. |
| **Apply & Restart** | *(appears when needed)* | — | Saves restart-required display changes and safely relaunches Melee HD after a 2-step confirmation. |

### Audio

| Setting | Choices | Default | What it does |
| --- | --- | --- | --- |
| **Reverb** | Off, On | On | Echo on stages and in the menus. |

### Gameplay

| Setting | Choices | Default | What it does |
| --- | --- | --- | --- |
| **UCF** | Off, On | On | Universal Controller Fix: tournament-standard dashback and shield drop. |
| **Unlock All** | Off, On | Off | Opens every fighter, stage, mode, Event Match and bonus option while it's on. It is read-only: it never writes those unlocks into your Memory Card, so turn it off and your own progress is back. Unlock events (challenger fights and the "unlocked" messages) are suppressed while it's on. Records, trophies and play time you earn still save as normal. **Restore Defaults** on the Gameplay page keeps this setting. |
| **Frozen Stadium** | Off, On | Off | Pokémon Stadium stays in its neutral layout. |
| **Right Stick in 1P** | Off, On | On | The right stick does smash attacks in Classic, Adventure, All-Star, Event Match, Training, Target Test, Home-Run Contest and Multi-Man Melee. This replaces the right-stick camera in those modes. |
| **Show Hitboxes** | Off, On | Off | Training only: pause, press **SELECT** (**L + R + SELECT** on the Classic layout) and open **Gameplay**. Shows where attacks hit and where fighters can be hit. It's off again the next time you start the game. |
| **Online Delay** | Auto, 1–6 frames | Auto | Manual input delay for online matches. **Auto** starts at 1f on LAN / 2f online and adapts to ping (down to 1f under 22 ms RTT). |
| **Low-Lag Queue Drain** | Off, On | On | Drains stale queued frames to minimize input latency. |

### Controls

| Setting | Choices | Default | What it does |
| --- | --- | --- | --- |
| **Button Layout** | | See above | Shows your controller, lets you rebind any button (including D-pad and 4 rear touch zones), pick a preset, or switch ports (`P1`–`P4`). |
| **Tap Jump** *(offline)* | Off, On | On | Tilt Left Stick up to jump. Always forced **On** in online matches. |
| **Right Stick** *(offline)* | Smash, Tilt | Smash | Grounded right-stick behavior (**Smash** or **Tilt**; aerials in the air always stay aerials). Always forced to **Smash** online. |
| **Shield+Jump Grab** | Off, Grab, JC Grab | Off | Pressing Shield (`L`/`R`) + Jump (`X`/`Y`) together triggers Grab or a 1-frame Jump-Cancel Grab without breaking wavedashes or OOS jumps. |
| **Stick Range** | Melee, Full | Melee | **Melee** scales the Vita sticks to a GameCube pad's range, for clean walks, dashes and tilts. **Full** passes the raw stick. |
| **Stick Dead Zone** | 1–10 | 3 | How far the Left Stick moves before it counts (Melee range). |
| **Stick Reach** | 1–10 | 5 | Lower means a full Left Stick throw needs less travel. |
| **Stick Curve** | Linear, Smooth, Precise, Fine | Linear | Power response curve (`1.0` / `1.25` / `1.5` / `1.75`) for finer control over walks and tilts while keeping full rim range. |
| **Stick Gate** | Round, Octagon | Round | **Round** keeps full range at every angle; **Octagon** adds GameCube-style notches. |
| **Cardinal Snap** | 0–10 | 4 | Pulls near-straight angles onto the axis. 0 is off. |
| **Diagonal Notches** | Off, Shield Drop, SD + Wavedash | Off | Snaps downward diagonal rim inputs to Vanilla + UCF shield-drop `(±57, -55)` and wavedash `(±76, -24)` coordinates. |
| **Snapback Filter** | Off, 1 frame, 2 frames | Off | Ignores the little bounce when you let go of the stick. |
| **C-Stick Dead Zone** | 1–10 | 4 | Independent dead zone for the Right Stick (Melee range). |
| **C-Stick Reach** | 1–10 | 5 | Independent travel-to-full-throw scaling for the Right Stick. |
| **Trigger Mode** | Analog + Click, Digital Only, Analog Only | Analog + Click | Controls how DualShock 3/4 analog `L2`/`R2` triggers split light shield and digital hard press. |
| **Trigger Click** | 120–240 (step 5) | 175 | Analog depth where `L2`/`R2` registers a digital hard press (when **Trigger Mode** is **Analog + Click**). |
| **Light Shield** | 1–10 | 4 | How hard the Light Shield button (or Light Shield Mod) presses. |
| **Rear Touch Speed** *(handheld)* | Fast 1f, Balanced 2f, Safe 3f | Balanced 2f | Debounce frames required to trigger handheld rear touch bindings. |
| **Extra Controllers** *(handheld)* | Auto, Mirror P1, Own Players | Auto | Controls how Bluetooth DS3/DS4 controllers paired via plug-in act on a handheld: **Auto** mirrors P1 until independent presses promote it to P2, **Mirror P1** keeps the first BT pad mirrored to P1 (with analog triggers & rumble), and **Own Players** assigns paired pads directly to P2–P4. |
| **Touch in Menus** *(handheld)* | Off, On | On | Tap menus, fighters and stages. Matches use buttons only. |
| **Vibration** *(DS3/DS4)* | 0–10 | 6 | Vibration strength for DualShock 3 and 4 controllers. 0 is off. Rumble stops when the Vita sleeps. |

Each page ends with **Restore Defaults** (press confirm twice). Your v1.0/v1.1 settings and custom button layouts migrate automatically on first launch.

---

## PS TV & Multi-Controller Play

- **Up to four players.** Pair DualShock 3 (over a USB cable first) or DualShock 4 (Bluetooth) controllers on PS TV, or use **Extra Controllers** on a handheld Vita with a Bluetooth controller plug-in. Players 1–4 keep stable slots even if a pad disconnects.
- **Per-port button layouts.** Open **HD Settings → Controls → Button Layout** and press **L1 / R1** to edit `P1`–`P4` independently.
- **Any player can open HD Settings** from the pause menu.
- **Online, Same Wi-Fi and Nearby** use one controller per console.
