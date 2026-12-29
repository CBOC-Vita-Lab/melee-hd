#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <psp2/ctrl.h>
#include "pad_stick.h"
#include "pad_mapping.h"

int main(int argc, char** argv)
{
  (void) argc; (void) argv;
  MeleePadStickCfg c = {1, 3, 5, 4, 1, 0, 0};
  int ox, oy, fails = 0;

  printf("== table: raw (x,y) -> GC main stick (default cfg), circle sweep radius 111\n angle  raw(x,y)      gc(x,y)   |gc|\n");
  for (int a = 0; a <= 90; a += 5) {
    int x = lround(111 * cos(a * M_PI / 180)), y = lround(111 * sin(a * M_PI / 180));
    melee_pad_stick_map(&c, x, y, 80, &ox, &oy);
    printf(" %3d   (%4d,%4d)   (%3d,%3d)   %.1f\n", a, x, y, ox, oy, sqrt(ox * ox + oy * oy));
  }
  printf("== along +x (y=0), main\n raw gc :");
  int xs[] = {0, 6, 12, 13, 20, 40, 60, 80, 100, 111, 127};
  for (unsigned i = 0; i < sizeof xs / sizeof *xs; i++) {
    melee_pad_stick_map(&c, xs[i], 0, 80, &ox, &oy);
    printf(" %d->%d", xs[i], ox);
  }
  printf("\n");

  /* invariants over the whole raw square (linear curve) */
  int maxr = 0;
  for (int x = -127; x <= 127; x++) for (int y = -127; y <= 127; y++) {
    for (int g = 0; g < 2; g++) {
      c.gate = g;
      melee_pad_stick_map(&c, x, y, 80, &ox, &oy);
      if (abs(ox) > 80 || abs(oy) > 80) { fails++; printf("A %d %d\n", x, y); }
      int sx, sy;
      melee_pad_stick_map(&c, -x, -y, 80, &sx, &sy);
      if (sx != -ox || sy != -oy) { fails++; if (fails < 5) printf("S %d %d\n", x, y); }
      if (g == 1) {
        double r = sqrt(ox * ox + oy * oy);
        int rr = (int) ceil(r);
        if (rr > maxr) maxr = rr;
        if (r > 81.0) { fails++; if (fails < 8) printf("R %d %d -> %d %d\n", x, y, ox, oy); }
      }
    }
  }
  c.gate = 1;
  melee_pad_stick_map(&c, 111, 0, 80, &ox, &oy); if (ox != 80 || oy != 0) fails++;
  melee_pad_stick_map(&c, 0, -111, 80, &ox, &oy); if (ox != 0 || oy != -80) fails++;

  /* === Stick response curves (0=Linear 1.0, 1=Smooth 1.25, 2=Precise 1.5, 3=Fine 1.75) === */
  {
    MeleePadStickCfg cc = {1, 3, 5, 0, 0, 0, 0};
    for (int cv = 0; cv <= 3; ++cv) {
      int prev = -1;
      cc.curve = (uint8_t) cv;
      /* Deadzone <= 12 -> exact 0 */
      for (int r = 0; r <= 12; ++r) {
        melee_pad_stick_map(&cc, r, 0, 80, &ox, &oy);
        if (ox != 0 || oy != 0) { fails++; printf("curve %d dz r=%d -> (%d,%d)\n", cv, r, ox, oy); }
      }
      /* Monotonicity across 0..127 */
      for (int r = 0; r <= 127; ++r) {
        melee_pad_stick_map(&cc, r, 0, 80, &ox, &oy);
        if (ox < prev || ox > 80 || oy != 0) { fails++; printf("curve %d mono r=%d ox=%d prev=%d\n", cv, r, ox, prev); }
        prev = ox;
      }
      /* Rim reach (111..127) -> exact 80 */
      melee_pad_stick_map(&cc, 111, 0, 80, &ox, &oy);
      if (ox != 80 || oy != 0) { fails++; printf("curve %d rim 111 -> (%d,%d)\n", cv, ox, oy); }
      melee_pad_stick_map(&cc, -127, 0, 80, &ox, &oy);
      if (ox != -80 || oy != 0) { fails++; printf("curve %d rim -127 -> (%d,%d)\n", cv, ox, oy); }
      /* Sign symmetry */
      for (int x = -127; x <= 127; x += 5) for (int y = -127; y <= 127; y += 5) {
        int sx, sy;
        melee_pad_stick_map(&cc, x, y, 80, &ox, &oy);
        melee_pad_stick_map(&cc, -x, -y, 80, &sx, &sy);
        if (sx != -ox || sy != -oy || abs(ox) > 80 || abs(oy) > 80) {
          fails++; if (fails < 10) printf("curve %d sym (%d,%d)\n", cv, x, y);
        }
      }
    }
    /* Ordering at mid-range (raw = 60): Fine 1.75 < Precise 1.5 < Smooth 1.25 < Linear 1.0 */
    int v[4];
    for (int cv = 0; cv <= 3; ++cv) {
      cc.curve = (uint8_t) cv;
      melee_pad_stick_map(&cc, 60, 0, 80, &v[cv], &oy);
    }
    if (!(v[3] < v[2] && v[2] < v[1] && v[1] < v[0])) {
      fails++; printf("curve ordering at raw 60: %d %d %d %d\n", v[0], v[1], v[2], v[3]);
    }
  }

  /* === Diagonal / Shield-Drop & Wavedash notch snapping === */
  {
    MeleePadStickCfg dc = {1, 3, 5, 4, 0, 0, 1};
    /* Shield-Drop mode (1): downward 45 deg and 54 deg near rim snap to (+-57, -55) (above vanilla -0.7000 spotdodge & on UCF rim) */
    melee_pad_stick_map(&dc, 78, -78, 80, &ox, &oy);
    if (ox != 57 || oy != -55) { fails++; printf("shield-drop 45R -> (%d,%d)\n", ox, oy); }
    melee_pad_stick_map(&dc, -78, -78, 80, &ox, &oy);
    if (ox != -57 || oy != -55) { fails++; printf("shield-drop 45L -> (%d,%d)\n", ox, oy); }
    melee_pad_stick_map(&dc, 65, -90, 80, &ox, &oy);
    if (ox != 57 || oy != -55) { fails++; printf("shield-drop 54R -> (%d,%d)\n", ox, oy); }
    /* Upward diagonal must NOT snap */
    melee_pad_stick_map(&dc, 65, 90, 80, &ox, &oy);
    if (ox == 57 && oy == 55) { fails++; printf("upward diag wrongly snapped: (%d,%d)\n", ox, oy); }
    /* Gentle downward tilt (r=42) must NOT snap */
    melee_pad_stick_map(&dc, 30, -30, 80, &ox, &oy);
    if (ox == 57 || oy == -55) { fails++; printf("gentle tilt wrongly snapped: (%d,%d)\n", ox, oy); }
    /* Full horizontal rim stays exact (+-80, 0) for UCF */
    melee_pad_stick_map(&dc, 111, 0, 80, &ox, &oy);
    if (ox != 80 || oy != 0) { fails++; printf("UCF horizontal rim broken: (%d,%d)\n", ox, oy); }
    melee_pad_stick_map(&dc, -111, 0, 80, &ox, &oy);
    if (ox != -80 || oy != 0) { fails++; printf("UCF -horizontal rim broken: (%d,%d)\n", ox, oy); }
    /* Mode 1 does NOT snap low-angle wavedash (13 deg = (108,-25) naturally maps to (78,-18), not (76,-24)) */
    melee_pad_stick_map(&dc, 108, -25, 80, &ox, &oy);
    if (ox == 76 && oy == -24) { fails++; printf("mode 1 wrongly snapped wavedash\n"); }
    /* Mode 2 (Shield-Drop + Wavedash): low downward angles (~13..22 deg) snap to (+-76, -24), even with octagon gate */
    dc.diag_notch = 2;
    for (int g = 0; g < 2; ++g) {
      dc.gate = (uint8_t) g;
      melee_pad_stick_map(&dc, 108, -25, 80, &ox, &oy);
      if (ox != 76 || oy != -24) { fails++; printf("wavedash 13deg R g=%d -> (%d,%d)\n", g, ox, oy); }
      melee_pad_stick_map(&dc, -106, -33, 80, &ox, &oy);
      if (ox != -76 || oy != -24) { fails++; printf("wavedash L g=%d -> (%d,%d)\n", g, ox, oy); }
      melee_pad_stick_map(&dc, 78, -78, 80, &ox, &oy);
      if (ox != 57 || oy != -55) { fails++; printf("mode2 shield-drop g=%d -> (%d,%d)\n", g, ox, oy); }
    }
  }

  /* === Trigger evaluation (Analog+Click, Digital Only, Analog Only, hard press 120..240) === */
  {
    bool dig; uint8_t ana;
    /* Default mode 0 (Analog+Click), default hard press 175 */
    melee_pad_eval_trigger(16, false, MELEE_VITA_TRIG_ANALOG_CLICK, 0, 75, &dig, &ana);
    if (dig || ana != 0) { fails++; printf("trig dz failed: %d %u\n", dig, ana); }
    melee_pad_eval_trigger(100, false, MELEE_VITA_TRIG_ANALOG_CLICK, 175, 75, &dig, &ana);
    if (dig || ana == 0 || ana >= 140) { fails++; printf("trig mid analog failed: %d %u\n", dig, ana); }
    melee_pad_eval_trigger(174, false, MELEE_VITA_TRIG_ANALOG_CLICK, 175, 75, &dig, &ana);
    if (dig || ana != 139) { fails++; printf("trig 174 below 175: %d %u\n", dig, ana); }
    melee_pad_eval_trigger(175, false, MELEE_VITA_TRIG_ANALOG_CLICK, 175, 75, &dig, &ana);
    if (!dig || ana != 255) { fails++; printf("trig 175 hard press: %d %u\n", dig, ana); }
    /* Custom hard press 120 and 240 */
    melee_pad_eval_trigger(120, false, MELEE_VITA_TRIG_ANALOG_CLICK, 120, 75, &dig, &ana);
    if (!dig || ana != 255) { fails++; printf("trig hp 120 failed\n"); }
    melee_pad_eval_trigger(200, false, MELEE_VITA_TRIG_ANALOG_CLICK, 240, 75, &dig, &ana);
    if (dig || ana == 0 || ana > 140) { fails++; printf("trig hp 240 mid failed: %d %u\n", dig, ana); }
    /* Mode 1: Digital Only -> zero analog below 64, instant digital + 255 at >= 64 */
    melee_pad_eval_trigger(63, false, MELEE_VITA_TRIG_DIGITAL_ONLY, 175, 75, &dig, &ana);
    if (dig || ana != 0) { fails++; printf("trig digital-only 63 leaked analog: %d %u\n", dig, ana); }
    melee_pad_eval_trigger(64, false, MELEE_VITA_TRIG_DIGITAL_ONLY, 175, 75, &dig, &ana);
    if (!dig || ana != 255) { fails++; printf("trig digital-only 64 failed: %d %u\n", dig, ana); }
    /* Mode 2: Analog Only -> never clicks even at 255 */
    melee_pad_eval_trigger(255, true, MELEE_VITA_TRIG_ANALOG_ONLY, 175, 75, &dig, &ana);
    if (dig || ana != 140) { fails++; printf("trig analog-only 255 failed: %d %u\n", dig, ana); }
    melee_pad_eval_trigger(0, true, MELEE_VITA_TRIG_ANALOG_ONLY, 175, 75, &dig, &ana);
    if (dig || ana != 75) { fails++; printf("trig analog-only digital fallback failed: %d %u\n", dig, ana); }
  }

  /* === pad_mapping.h: L/R twin rule, duplicate bindings, new actions, clear/bind/assign === */
  {
    uint8_t m[MELEE_VITA_BUTTON_COUNT], v2[MELEE_VITA_V2_BUTTON_COUNT];
    melee_vita_pad_mapping_defaults(m);
    if (!melee_vita_pad_mapping_valid(m)) fails++;
    if (m[MELEE_VITA_BUTTON_L2] != MELEE_VITA_ACTION_LIGHT_SHIELD) fails++;
    if (!melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_REAR_TL, MELEE_VITA_ACTION_LIGHT_SHIELD)) fails++;
    if (m[MELEE_VITA_BUTTON_REAR_TL] != MELEE_VITA_ACTION_LIGHT_SHIELD || m[MELEE_VITA_BUTTON_L2] != MELEE_VITA_ACTION_UNBOUND) {
      fails++; printf("LS move %d %d\n", m[MELEE_VITA_BUTTON_REAR_TL], m[MELEE_VITA_BUTTON_L2]);
    }
    if (!melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_REAR_TL) || !melee_vita_pad_mapping_valid(m)) fails++;
    if (melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_CROSS)) fails++; /* sole A cannot be cleared */
    if (!melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_REAR_TR, MELEE_VITA_ACTION_Z) ||
        m[MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_Z ||
        m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_UNBOUND ||
        !melee_vita_pad_mapping_valid(m)) fails++;
    if (melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_CIRCLE, MELEE_VITA_ACTION_LIGHT_SHIELD)) fails++; /* sole B protected */
    melee_vita_pad_mapping_defaults(m);
    if (!melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_CROSS, MELEE_VITA_ACTION_B) ||
        m[0] != MELEE_VITA_ACTION_B || m[1] != MELEE_VITA_ACTION_A) fails++;
    for (int i = 0; i < MELEE_VITA_V2_BUTTON_COUNT; i++) v2[i] = i < 8 ? i : MELEE_VITA_ACTION_UNBOUND;
    if (!melee_vita_pad_mapping_migrate_v2(m, v2) ||
        m[MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_UNBOUND ||
        m[MELEE_VITA_BUTTON_D_UP] != MELEE_VITA_ACTION_DPAD_UP) fails++;

    /* L/R Shield Twin Rule on Brawler & Competitive: SELECT can be unbound or bound to Short Hop / Light Shield! */
    melee_vita_pad_mapping_defaults_handheld(m);
    if (!melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_SELECT) ||
        m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_UNBOUND ||
        !melee_vita_pad_mapping_valid(m)) { fails++; printf("L/R twin: could not clear SELECT (L) on Brawler\n"); }
    /* Now R is the sole shield: clearing R must FAIL! */
    if (melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_R)) { fails++; printf("L/R twin: allowed removing sole shield R\n"); }
    /* Assigning Short Hop onto SELECT on Brawler succeeds (L is twin of R) */
    melee_vita_pad_mapping_defaults_handheld(m);
    if (!melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_SELECT, MELEE_VITA_ACTION_SHORT_HOP) ||
        m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_SHORT_HOP ||
        !melee_vita_pad_mapping_valid(m)) { fails++; printf("L/R twin: Short Hop on SELECT failed\n"); }
    /* Competitive preset: SELECT holds R, L holds L -> SELECT can be freed! */
    melee_vita_pad_preset_mapping(m, false, MELEE_VITA_PRESET_HANDHELD_COMPETITIVE);
    if (!melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_SELECT) || !melee_vita_pad_mapping_valid(m)) {
      fails++; printf("L/R twin: could not clear SELECT on Competitive\n");
    }
    if (melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_L)) {
      fails++; printf("L/R twin: allowed removing sole shield L on Competitive\n");
    }

    /* Duplicate Action Bindings: two Light Shield, two Jump, two A buttons all valid */
    melee_vita_pad_mapping_defaults_handheld(m);
    if (!melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_REAR_TL, MELEE_VITA_ACTION_LIGHT_SHIELD) ||
        !melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_REAR_BL, MELEE_VITA_ACTION_LIGHT_SHIELD) ||
        !melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_REAR_TR, MELEE_VITA_ACTION_X) ||
        !melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_D_LEFT, MELEE_VITA_ACTION_A) ||
        !melee_vita_pad_mapping_valid(m)) {
      fails++; printf("duplicate bindings failed\n");
    }
    /* Since SQUARE and D_LEFT both bind A, clearing SQUARE now succeeds, and then clearing D_LEFT fails! */
    if (!melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_SQUARE)) { fails++; printf("duplicate A clear 1st failed\n"); }
    if (melee_vita_pad_mapping_clear(m, MELEE_VITA_BUTTON_D_LEFT)) { fails++; printf("duplicate A allowed clearing last A\n"); }
    /* H3: action-centric assign() moving Z off REAR GRAB (TR+BR) clears BOTH duplicate slots cleanly */
    melee_vita_pad_preset_mapping(m, false, MELEE_VITA_PRESET_HANDHELD_REAR_Z);
    if (!melee_vita_pad_mapping_assign(m, MELEE_VITA_BUTTON_SELECT, MELEE_VITA_ACTION_Z) ||
        m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_Z ||
        m[MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_UNBOUND ||
        m[MELEE_VITA_BUTTON_REAR_BR] != MELEE_VITA_ACTION_UNBOUND ||
        !melee_vita_pad_mapping_valid(m)) {
      fails++; printf("H3 assign duplicate clear failed: sel=%d tr=%d br=%d\n",
                      m[MELEE_VITA_BUTTON_SELECT], m[MELEE_VITA_BUTTON_REAR_TR], m[MELEE_VITA_BUTTON_REAR_BR]);
    }
    /* Bind new pure-PADStatus actions onto D-pad & Rear */
    if (!melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_D_UP, MELEE_VITA_ACTION_SHORT_HOP) ||
        !melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_D_DOWN, MELEE_VITA_ACTION_FULL_HOP) ||
        !melee_vita_pad_mapping_bind(m, MELEE_VITA_BUTTON_D_RIGHT, MELEE_VITA_ACTION_LIGHT_SHIELD_MOD) ||
        !melee_vita_pad_mapping_valid(m)) {
      fails++; printf("new v1.2 actions bind failed\n");
    }
  }

  /* === 4-Zone Rear Touch + Configurable Debounce (1, 2, 3 frames) === */
  {
    /* Panel 1000 x 1000: edge X = [0..199, 800..999], edge Y = [0..99, 900..999] */
    if (melee_vita_rear_quadrant(300, 250, 1000, 1000) != 1u) { fails++; printf("rear TL\n"); }
    if (melee_vita_rear_quadrant(700, 250, 1000, 1000) != 2u) { fails++; printf("rear TR\n"); }
    if (melee_vita_rear_quadrant(300, 750, 1000, 1000) != 4u) { fails++; printf("rear BL\n"); }
    if (melee_vita_rear_quadrant(700, 750, 1000, 1000) != 8u) { fails++; printf("rear BR\n"); }
    if (melee_vita_rear_quadrant(100, 250, 1000, 1000) != 0u) { fails++; printf("rear left edge\n"); }
    if (melee_vita_rear_quadrant(900, 750, 1000, 1000) != 0u) { fails++; printf("rear right edge\n"); }
    if (melee_vita_rear_quadrant(300, 50, 1000, 1000) != 0u) { fails++; printf("rear top edge\n"); }
    if (melee_vita_rear_quadrant(700, 950, 1000, 1000) != 0u) { fails++; printf("rear bottom edge\n"); }
    for (int db = 1; db <= 3; ++db) {
      MeleeVitaRearFilter rf;
      memset(&rf, 0, sizeof rf);
      /* Resting finger on BL (bit 2) at init is blocked */
      if (melee_vita_rear_filter_ex(&rf, 4u, db) != 0u) { fails++; printf("rear db=%d resting fired\n", db); }
      if (melee_vita_rear_filter_ex(&rf, 4u, db) != 0u) { fails++; printf("rear db=%d resting still fired\n", db); }
      if (melee_vita_rear_filter_ex(&rf, 0u, db) != 0u) { fails++; printf("rear db=%d lift\n", db); }
      /* Fresh press on BR (bit 3) fires on exact frame `db` */
      for (int f = 1; f < db; ++f) {
        if (melee_vita_rear_filter_ex(&rf, 8u, db) != 0u) { fails++; printf("rear db=%d fired early at %d\n", db, f); }
      }
      if (melee_vita_rear_filter_ex(&rf, 8u, db) != 8u) { fails++; printf("rear db=%d did not fire at %d\n", db, db); }
      /* Release requires 2 empty reads */
      if (melee_vita_rear_filter_ex(&rf, 0u, db) != 8u) { fails++; printf("rear db=%d dropped on 1st empty\n", db); }
      if (melee_vita_rear_filter_ex(&rf, 0u, db) != 0u) { fails++; printf("rear db=%d stuck after 2nd empty\n", db); }
    }
  }

  /* === Handheld Extra Controllers multi-pad planner (Auto / Mirror P1 / Own Players) === */
  {
    MeleeVitaPadPlanState ps;
    MeleeVitaPadPlanOut po;
    uint8_t paired[5] = {0, 1, 1, 0, 0};
    uint32_t btns[5] = {0, 0, 0, 0, 0};

    /* MIRROR: port 1 mirrors P1, port 2 is P2 */
    melee_vita_pad_plan_reset(&ps);
    melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_MIRROR, paired, btns, &po);
    if (po.src[0] != 0 || po.mirror != 1 || po.src[1] != 2 || po.src[2] != -1) {
      fails++; printf("plan MIRROR: src=%d,%d,%d mirror=%d\n", po.src[0], po.src[1], po.src[2], po.mirror);
    }

    /* OWN: port 1 is P2, port 2 is P3, no mirror */
    melee_vita_pad_plan_reset(&ps);
    melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_OWN, paired, btns, &po);
    if (po.src[0] != 0 || po.mirror != -1 || po.src[1] != 1 || po.src[2] != 2 || po.src[3] != -1) {
      fails++; printf("plan OWN: src=%d,%d,%d mirror=%d\n", po.src[0], po.src[1], po.src[2], po.mirror);
    }
    /* Slot stability: unplug port 1 (P2) -> port 2 stays P3 (channel 2), does NOT jump to P2! */
    paired[1] = 0;
    melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_OWN, paired, btns, &po);
    if (po.src[1] != -1 || po.src[2] != 2) {
      fails++; printf("plan stability failed: src[1]=%d src[2]=%d\n", po.src[1], po.src[2]);
    }

    /* AUTO: while port 0 echoes port 1 (ds34vita), stays mirrored */
    paired[1] = 1; paired[2] = 0;
    melee_vita_pad_plan_reset(&ps);
    for (int f = 0; f < 10; ++f) {
      btns[0] = (f % 2) ? SCE_CTRL_CROSS : 0u;
      btns[1] = (f % 2) ? SCE_CTRL_CROSS : 0u;
      melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_AUTO, paired, btns, &po);
    }
    if (po.mirror != 1 || po.separate_learned != 0 || po.src[1] != -1) {
      fails++; printf("plan AUTO mirrored broke: mirror=%d sep=%d\n", po.mirror, po.separate_learned);
    }
    /* AUTO: 2 distinct presses on port 1 held 4 frames WITHOUT echo on port 0 -> promotes to P2 */
    for (int hit = 0; hit < 2; ++hit) {
      uint32_t b = hit == 0 ? SCE_CTRL_CROSS : SCE_CTRL_CIRCLE;
      btns[0] = 0; btns[1] = 0;
      melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_AUTO, paired, btns, &po);
      for (int f = 0; f < MELEE_VITA_PLAN_PENDING_FRAMES; ++f) {
        btns[0] = 0; btns[1] = b;
        melee_vita_pad_plan_step_handheld(&ps, MELEE_VITA_EXTRA_PADS_AUTO, paired, btns, &po);
      }
    }
    if (po.mirror != -1 || po.separate_learned != 1 || po.src[1] != 1) {
      fails++; printf("plan AUTO promote failed: mirror=%d sep=%d src1=%d\n", po.mirror, po.separate_learned, po.src[1]);
    }
  }

  /* === snapback filter === */
  {
    static const int rel[]  = {80, 80, 40, -35, -20, 0, 0};
    static const int slow[] = {80, 60, 30, 0, 0, 0, 0};
    static const int rev[]  = {80, 80, -70, -80, -80, 0, 0};
    static const int pivot[]= {80, 80, -30, -80, -80, 0, 0};
    const int* tr[4] = {rel, slow, rev, pivot};
    for (int n = 1; n <= 2; n++) for (int k = 0; k < 4; k++) {
      MeleePadSnap st = {0, 0, 0, 0}; int changed = 0;
      for (int i = 0; i < 7; i++) {
        int fx, fy;
        melee_pad_snap_filter(&st, n, 80, tr[k][i], 0, &fx, &fy);
        if (fx != tr[k][i]) changed++;
      }
      if (k == 1 && changed) fails++;
      if (k == 2 && changed) fails++;
      if (k == 0 && changed == 0) fails++;
    }
    for (int x = -80; x <= 80; x++) {
      MeleePadSnap st = {0, 0, 0, 0}; int fx, fy;
      melee_pad_snap_filter(&st, 0, 80, x, 0, &fx, &fy);
      if (fx != x) fails++;
    }
  }

  /* === device defaults and presets === */
  {
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    for (int tv = 0; tv < 2; tv++) {
      melee_vita_pad_mapping_defaults_for_device(m, tv);
      if (!melee_vita_pad_mapping_valid(m)) { fails++; printf("defaults tv=%d invalid\n", tv); }
      for (int a = 0; a < MELEE_VITA_ACTION_REQUIRED_COUNT; a++) {
        int n = 0;
        for (int i = 0; i < MELEE_VITA_BUTTON_COUNT; i++) if (m[i] == a) n++;
        if (n != 1) { fails++; printf("defaults tv=%d action %d bound %d times\n", tv, a, n); }
      }
      if (tv && m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_UNBOUND) { fails++; printf("PS TV SELECT bound\n"); }
      if (melee_vita_pad_preset_match(m, tv) != 0) { fails++; printf("defaults tv=%d not preset 0\n", tv); }
      if (melee_vita_pad_preset_count(tv) != (tv ? 2 : 4)) fails++;
      for (int k = 0; k < melee_vita_pad_preset_count(tv); k++) {
        uint8_t p[MELEE_VITA_BUTTON_COUNT];
        if (!melee_vita_pad_preset_mapping(p, tv, k)) { fails++; printf("preset tv=%d %d invalid\n", tv, k); continue; }
        if (melee_vita_pad_preset_match(p, tv) != k) { fails++; printf("preset tv=%d %d not distinct\n", tv, k); }
        for (int i = 0; i < MELEE_VITA_BUTTON_COUNT; i++) {
          if (p[i] == MELEE_VITA_ACTION_UNBOUND) continue;
          if (tv && i >= MELEE_VITA_BUTTON_REAR_TL && i <= MELEE_VITA_BUTTON_REAR_BR) { fails++; printf("PS TV preset %d uses rear\n", k); }
          if (!tv && i >= MELEE_VITA_BUTTON_L2 && i <= MELEE_VITA_BUTTON_R3) { fails++; printf("handheld preset %d needs L2-R3\n", k); }
        }
        if (tv && p[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_UNBOUND) { fails++; printf("PS TV preset %d binds SELECT\n", k); }
      }
      if (melee_vita_pad_preset_mapping(m, tv, melee_vita_pad_preset_count(tv))) fails++;
    }
    melee_vita_pad_preset_mapping(m, 0, MELEE_VITA_PRESET_HANDHELD_REAR_Z);
    if (m[MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_Z ||
        m[MELEE_VITA_BUTTON_REAR_BR] != MELEE_VITA_ACTION_Z ||
        m[MELEE_VITA_BUTTON_SELECT] != MELEE_VITA_ACTION_UNBOUND) fails++;
  }

  /* === control-settings.bin v1..v5 migration === */
  {
    uint8_t f[128], out_all[MELEE_VITA_PAD_PORTS][MELEE_VITA_BUTTON_COUNT];
    uint8_t brawler[MELEE_VITA_BUTTON_COUNT], classic[MELEE_VITA_BUTTON_COUNT], combined[MELEE_VITA_BUTTON_COUNT], x[MELEE_VITA_BUTTON_COUNT];
    uint8_t v4_classic[14] = {0, 1, 2, 3, 4, 5, 6, 7, 255, 255, 255, 255, 255, 255};
    uint8_t v4_combined[14] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 255, 255, 255, 255, 255};
    uint8_t v4_rear_grab[14] = {0, 1, 2, 3, 4, 5, 255, 7, 255, 255, 255, 255, 255, 6};
    uint8_t v4_rear_ls[14] = {0, 1, 2, 3, 4, 5, 6, 7, 255, 255, 255, 255, 8, 255};
    uint32_t magic = MELEE_VITA_PAD_CONFIG_MAGIC, ver;
    size_t n; int r;
    melee_vita_pad_mapping_defaults_handheld(brawler);
    melee_vita_pad_mapping_classic_handheld(classic);
    melee_vita_pad_mapping_defaults(combined);

#define MK(V, MAP, CNT) do { ver = (V); memcpy(f, &magic, 4); memcpy(f + 4, &ver, 4); memcpy(f + 8, (MAP), (CNT)); n = 8 + (CNT); } while (0)
#define EXPECT0(TV, RES, MAP, WHAT) do { \
      memset(out_all, 0xEE, sizeof out_all); \
      r = melee_vita_pad_config_parse_all(f, n, (TV), out_all); \
      const uint8_t* want_ = (MAP); \
      if (r != (RES) || (want_ && memcmp(out_all[0], want_, MELEE_VITA_BUTTON_COUNT))) { \
        fails++; printf("config: %s -> %d\n", WHAT, r); \
      } else if (want_ && (RES) != MELEE_VITA_PAD_CONFIG_CURRENT) { \
        for (int pp = 1; pp < MELEE_VITA_PAD_PORTS; ++pp) \
          if (memcmp(out_all[pp], out_all[0], MELEE_VITA_BUTTON_COUNT)) { fails++; printf("config: %s port %d mismatch\n", WHAT, pp); } \
      } \
    } while (0)

    /* v3 old default migrates to Brawler */
    MK(3, v4_classic, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, brawler, "v3 old default -> Brawler");
    MK(3, v4_combined, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, brawler, "v3 combined -> Brawler");
    /* v3 padded 24B */
    MK(3, v4_classic, 14); f[22] = 0xAB; f[23] = 0xCD; n = 24;
    EXPECT0(false, MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, brawler, "v3 padded 24B -> Brawler");
    /* v4 Classic MUST STAY Classic (not overwritten with Brawler!) */
    MK(4, v4_classic, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_UPGRADED, classic, "v4 Classic kept as UPGRADED");
    MK(4, v4_classic, 14); f[22] = f[23] = 0; n = 24; EXPECT0(false, MELEE_VITA_PAD_CONFIG_UPGRADED, classic, "v4 padded 24B Classic kept");
    /* v4 Rear Grab migrates Rear Right -> BOTH REAR_TR & REAR_BR (matching v5 REAR GRAB preset!) */
    melee_vita_pad_preset_mapping(x, false, MELEE_VITA_PRESET_HANDHELD_REAR_Z);
    MK(4, v4_rear_grab, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_UPGRADED, x, "v4 Rear Grab -> TR+BR");
    /* v4 Rear Left = Light Shield migrates -> BOTH REAR_TL & REAR_BL */
    memcpy(x, classic, sizeof x);
    x[MELEE_VITA_BUTTON_REAR_TL] = MELEE_VITA_ACTION_LIGHT_SHIELD;
    x[MELEE_VITA_BUTTON_REAR_BL] = MELEE_VITA_ACTION_LIGHT_SHIELD;
    MK(4, v4_rear_ls, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_UPGRADED, x, "v4 Rear Left LS -> TL+BL");
    /* v1 & v2 migrations */
    MK(2, v4_classic, 12); EXPECT0(false, MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, brawler, "v2 old default -> Brawler");
    MK(1, v4_classic, 8); EXPECT0(false, MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, brawler, "v1 old default -> Brawler");
    /* v5 4-port distinct layouts round-trip */
    {
      uint8_t ports[MELEE_VITA_PAD_PORTS][MELEE_VITA_BUTTON_COUNT];
      melee_vita_pad_mapping_defaults_pstv(ports[0]);
      melee_vita_pad_preset_mapping(ports[1], true, MELEE_VITA_PRESET_PSTV_GAMECUBE);
      melee_vita_pad_mapping_defaults_pstv(ports[2]);
      ports[2][MELEE_VITA_BUTTON_D_UP] = MELEE_VITA_ACTION_SHORT_HOP;
      melee_vita_pad_mapping_defaults_pstv(ports[3]);
      ports[3][MELEE_VITA_BUTTON_L3] = MELEE_VITA_ACTION_LIGHT_SHIELD_MOD;
      ver = 5u;
      memcpy(f, &magic, 4); memcpy(f + 4, &ver, 4); memcpy(f + 8, ports, sizeof ports);
      n = MELEE_VITA_PAD_CONFIG_BYTES;
      r = melee_vita_pad_config_parse_all(f, n, true, out_all);
      if (r != MELEE_VITA_PAD_CONFIG_CURRENT || memcmp(out_all, ports, sizeof ports) != 0) {
        fails++; printf("v5 4-port round-trip failed: r=%d\n", r);
      }
      /* Corrupt port 2 -> BAD */
      f[8 + 2 * MELEE_VITA_BUTTON_COUNT + MELEE_VITA_BUTTON_START] = MELEE_VITA_ACTION_UNBOUND;
      if (melee_vita_pad_config_parse_all(f, n, true, out_all) != MELEE_VITA_PAD_CONFIG_BAD) {
        fails++; printf("v5 invalid port 2 accepted\n");
      }
    }
    /* Damaged files */
    MK(4, v4_classic, 14); f[0] ^= 1; EXPECT0(false, MELEE_VITA_PAD_CONFIG_BAD, NULL, "bad magic");
    MK(4, v4_classic, 14); n = 21; EXPECT0(false, MELEE_VITA_PAD_CONFIG_BAD, NULL, "short v4");
    MK(6, v4_classic, 14); EXPECT0(false, MELEE_VITA_PAD_CONFIG_BAD, NULL, "unknown version 6");
    if (MELEE_VITA_PAD_CONFIG_BYTES != 88) { fails++; printf("v5 bytes %u != 88\n", (unsigned) MELEE_VITA_PAD_CONFIG_BYTES); }
#undef MK
#undef EXPECT0
  }

  /* === rumble === */
  {
    uint8_t sm, lg; int on = 0;
    for (unsigned f = 0; f < 64; f++) { melee_vita_pad_rumble_level(1, true, f, &sm, &lg); if (lg) fails++; on += sm; }
    if (on != 64 * 3 / 8) { fails++; printf("DS3 pulse duty %d/64\n", on); }
    melee_vita_pad_rumble_level(2, true, 5, &sm, &lg); if (sm != 1 || lg != 0) fails++;
    for (unsigned s = 3; s <= 10; s++) { melee_vita_pad_rumble_level(s, true, 0, &sm, &lg); if (sm != 1 || lg < 0x40) fails++; }
    for (unsigned s = 0; s <= 10; s++) { melee_vita_pad_rumble_level(s, false, 0, &sm, &lg); if (sm != s * 25 || lg != s * 25) fails++; }
    melee_vita_pad_rumble_level(0, true, 0, &sm, &lg); if (sm || lg) fails++;
  }

  /* === Handheld shoulder normalization & 30 Hz edges & menu stick === */
  {
    uint32_t norm_l = melee_pad_handheld_normalize_shoulders(SCE_CTRL_LTRIGGER, 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
    uint32_t norm_r = melee_pad_handheld_normalize_shoulders(SCE_CTRL_RTRIGGER, 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
    uint32_t norm_ext = melee_pad_handheld_normalize_shoulders(SCE_CTRL_L2, 1, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
    if (norm_l != SCE_CTRL_L1 || norm_r != SCE_CTRL_R1 || norm_ext != SCE_CTRL_L2) fails++;

    uint32_t const sh_mask = (uint32_t) (SCE_CTRL_L1 | SCE_CTRL_R1);
    uint32_t accum = 0, prev = 0;
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1);
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1 | SCE_CTRL_R1);
    if (melee_pad_edge_consume(&accum, sh_mask) != (SCE_CTRL_L1 | SCE_CTRL_R1)) fails++;
    if (melee_pad_edge_consume(&accum, sh_mask) != 0u) fails++;

    MeleePadStickCfg mc = {1, 3, 5, 4, 0, 0, 0};
    int mx, my;
    melee_pad_stick_map_menu(&mc, 12, 0, 80, &mx, &my); if (mx != 0 || my != 0) fails++;
    melee_pad_stick_map_menu(&mc, 30, 0, 80, &mx, &my); if (mx < 30) fails++;
    melee_pad_stick_map_menu(&mc, 60, 0, 80, &mx, &my); if (mx != 80 || my != 0) fails++;
  }

  printf("invariant failures: %d  max |gc| %d\n", fails, maxr);
  return fails != 0;
}
