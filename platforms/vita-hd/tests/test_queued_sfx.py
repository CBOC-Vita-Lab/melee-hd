#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A sound that was asked for and has not run yet counts as playing, and the sound update gets a true answer in an online match too.

lbAudioAx_80027DF8 starts the Hammer / Starman jingle again whenever HSD_AudioSFXCheck says it stopped. Two game ticks can run before the audio driver
does, so a queued sound must not read as stopped. In a lockstep match the simulation is always told "stopped" (pc_net_audio_deaf); asked by
lbAudioAx_80027DF8 itself (net_sfx_private) that started the jingle again on every tick. Compiles the game's own functions against stubs.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
src = (ROOT / "src/sysdolphin/baselib/axdriver.c").read_text(encoding="utf-8")
m = re.search(r"^static bool HSD_AudioSFXCheck_ask\(int vid\)\n\{\n.*?^\}\n", src, re.M | re.S)
if not m:
    sys.exit("queued sfx: HSD_AudioSFXCheck_ask not found")
check = re.search(r"^bool HSD_AudioSFXCheck\(int vid\)\n\{\n.*?^\}\n", src, re.M | re.S)
if not check:
    sys.exit("queued sfx: HSD_AudioSFXCheck not found")
harness = r"""
#include <stdbool.h>
#include <stdio.h>
#define TARGET_PC 1
#define SMSTATE_MASK 0x30000
typedef struct { int unk, flags, x30, vID; } HSD_SM;
static HSD_SM AXDriver_804C45A0[0x60];
static int synth_live = -1; /* the sample voice the synth still plays */
static int HSD_SynthSFXCheck(int id) { return id >= 0 && id == synth_live ? id : -1; }
%s
static bool lockstep, asks_privately;
static bool net_sfx_is_handle(int v) { (void) v; return false; } /* hdnet hands out none */
static bool net_sfx_is_private(int v) { (void) v; return false; }
static int net_sfx_resolve(int v) { return v; }
static bool net_sfx_asks_privately(void) { return asks_privately; }
static bool pc_net_audio_deaf(bool* a) { if (lockstep) *a = false; return lockstep; }
static void pc_net_audio_deaf_note(bool b) { (void) b; }
%s
#define CHECK(c) do { if (!(c)) { printf("queued sfx: line %%d: %%s\n", __LINE__, #c); return 1; } } while (0)
int main(void)
{
    HSD_SM* v = &AXDriver_804C45A0[3];
    const int vid = 0x103;
    v->unk = vid, v->flags = 0x10000, v->x30 = -1, v->vID = -1;
    CHECK(HSD_AudioSFXCheck_ask(vid));                 /* queued: playing */
    v->x30 = 40, v->vID = 7, synth_live = 7;
    CHECK(HSD_AudioSFXCheck_ask(vid));                 /* running, sample on */
    synth_live = -1;
    CHECK(!HSD_AudioSFXCheck_ask(vid));                /* running, sample over */
    v->flags = 0, v->x30 = -1;
    CHECK(!HSD_AudioSFXCheck_ask(vid));                /* freed slot */
    CHECK(!HSD_AudioSFXCheck_ask(vid + 0x80));         /* another sound's id */
    CHECK(!HSD_AudioSFXCheck_ask(-1));
    v->flags = 0x10000, v->x30 = 40, v->vID = 7, synth_live = 7;
    CHECK(HSD_AudioSFXCheck(vid));                     /* offline */
    lockstep = true;
    CHECK(!HSD_AudioSFXCheck(vid));                    /* online, the simulation: the same answer on every console */
    asks_privately = true;
    CHECK(HSD_AudioSFXCheck(vid));                     /* online, the sound update: the truth */
    synth_live = -1;
    CHECK(!HSD_AudioSFXCheck(vid));
    puts("queued sfx: ok");
    return 0;
}
""" % (m.group(0), check.group(0))
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(harness)
    subprocess.run(["gcc", "-O1", "-Wall", "-o", str(Path(d) / "t"), str(c)], check=True)
    sys.exit(subprocess.run([str(Path(d) / "t")]).returncode)
