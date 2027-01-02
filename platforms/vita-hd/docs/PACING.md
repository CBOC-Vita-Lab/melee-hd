# Pacing: game speed is kept, pictures are what gets dropped

Melee's tick source is the HSD pad-sampler periodic OSAlarm (period 1/60 s, `lb_0195.c`): the scene loop spins on `lb_80019894()` until a sample is queued, runs one `gm_RunSimTick` per queued sample, then draws once. melee-Vita delivered up to 8 elapsed periods per pass, which at a long frame turns into a burst of ticks and a spiral.

Here a frame-clock alarm (period within 10% of OS_TIMER_CLOCK/60; `pace.c melee_pace_alarm_is_frame_clock`) is not timed by the OS timer. It is delivered by the display clock, pure logic in `src/vita_pace_core.h` (tested by `tests/pace_test.c`).

## Display clock (`MeleeDisplayClock`)
Follows the hardware refresh count (`sceDisplayGetVcount`, 59.94 Hz) while it moves, so there is no 60.00-vs-59.94 beat. When the count has not moved for two refresh times (panel off, after a suspend) it keeps counting by wall time (one count per 16,683 µs) until the hardware moves again, then absorbs one made-up count and follows 1:1. It is never more than one count ahead of the hardware and never goes backwards.

## Pacer (`melee_pace_core_due`)
`behind` = display counts since the last delivery.

| `behind` | Samples (ticks) queued | Result |
|---|---|---|
| 0 | 0 | the display has not moved |
| 1 | 1 | on time |
| 2..5 (late) | `min(behind, MAX_BATCH + div − 1)`: 2 at 60, 3 at 30 (`MELEE_PACE_MAX_BATCH` = 2) | the missed tick is run and one picture is drawn: a picture is skipped, game speed is kept. Anything beyond the cap is forgiven (not owed), so a slow turn never spirals |
| > 5 (stall: load step, shader compile, suspend) | 1 | forgiven, re-anchor (Galaxy `GXV_STALL_FORGIVE`) |

The game clock never runs ahead of the display clock (samples delivered <= counts passed). Input is read in the sampler handler (`PADRead`) during the delivery, right after the refresh that woke the game and before the tick it feeds.

**Catch-up is on by default** (`options.frame_skip = 1`, `src/options.c`): a turn that overruns by one refresh shows as one skipped picture with the game on time, which is what the original console does when it drops a frame. A turn that overruns by 2–4 refreshes still runs only 2 ticks at 60 (3 at 30), so the game loses a little speed rather than bursting. With `frame_skip = 0` the pacer re-anchors on a late turn and queues one sample (GameCube-style slowdown); that setting is not exposed in HD Settings.

**Networked matches never catch up.** While a lockstep match runs, `hdnet_pace_owns_ticks()` makes `pace.c` force `catch_up = 0`: the lockstep tick waits for confirmed remote inputs and the engine's own time sync stalls the console that is ahead, so a late refresh takes one sample and re-anchors.

`pc_os_wait_alarm()` (the game's pad-spin loop) sleeps in slices up to the next refresh and keeps polling the platform (pad, power button); `VIWaitForRetrace` waits for the refresh-count delta.

## Frame Rate 30 and menu30
With `options.frame_rate` = 30 (or Auto resolving to 30, or the menu cap) the pacer divides by two (`vita_pace_core.h` div 2): a delivery every second refresh carries two pad samples, so the scene loop runs two ticks and draws once; late deliveries carry up to 3 ticks (`MAX_BATCH + div − 1`) and stalls 2. The display callback (`vglSetDisplayCallback`, always installed) holds each picture for exactly two refreshes (`melee_pace_display_gate`). After a late picture the 30 Hz cadence keeps its new phase (up to 16.7 ms more display latency until the next stall). Input: both samples would read the same newest pad state, so `pace.c` latches a raw sample at the odd refresh, from a thread that waits for vblank (`melee_vita_pad_latch`, weak, try-lock only, 40 ms maximum age; nothing is latched at 60) and the first `PADRead` of the next delivery serves it. Measured at 498 MHz on three cores: game speed 100.0 %, display gaps all 2 refreshes.

`menu_cadence.h` (Auto only, outside a match, never while hdnet owns the ticks) caps a scene at 30 after a 45-picture settle and two 60-picture windows in a row with five or more pictures held 2-3 refreshes each (or one with 15 or more); each new scene starts at 60. Auto re-checks a boot answer of 30 at about 6 s and 20 s after boot and only ever upgrades it to 60 (a resume re-decides both ways). Netplay: each console keeps its own rate, lockstep ticks unchanged; 30 online is not verified on hardware.

## Counters and measurement
The `[PACE]` line also prints `vc`, `hz` and the display-gap histogram (`gaps` 1/2/3/4+). `MeleePace` counts `deliveries`, `samples`, `on_time`, `late`, `stalls`, `caught_up` (extra ticks run) and `dropped` (pictures not drawn, equal to `caught_up`); the `[PACE]` log line prints them. A frame rate from a log is pictures per retrace, not per assumed wall time: fps = swaps / retraces × 59.94 (see `docs/TECHNICAL.md`).

Simulated 59.94 Hz display (`tests/pace_test.c`): on time 3000/3000 ticks; 40 ms spike every 100 frames: absorbed; 200 ms stall every 300 frames: forgiven, no burst; 32-bit refresh-counter wraparound passes. Hardware behaviour on 4P Fountain of Dreams (final simulation A/B, SIMPERF-RESULTS.md): about 0–3.6 two-tick (caught-up) pictures a minute; late and stall counters were not recorded per 1,800 frames.
