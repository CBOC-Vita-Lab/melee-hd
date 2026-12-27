/* simulated-clock test of the controller */
#include "bootui_ctl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static double T; static unsigned nshow; static float cache=-1.f; static int btn; static double last_prog=-1; static int fades_ok=1; static int powers; static unsigned char hist[200000];
static double now_s(void){return T;} 
static void show(const uint32_t* px){ nshow++; }
static int buttons(void){int b=btn; btn=0; return b;}
static void sl(unsigned ms){ T+=ms/1000.0; bootui_ctl_tick(); }
static void pw(void){powers++;}
static void fatal(int on){ printf("  fatal=%d\n",on);} 
static float cf(void){return cache;}
static void lg(const char*l){printf("  %s\n",l);} 
static BootUiOps ops={now_s,show,buttons,sl,pw,fatal,cf,lg,0,0};
static void run(double secs){ double end=T+secs; while(T<end){ bootui_ctl_tick(); T+=0.033; } }
int main(void){
  BootUiConfig c; bootui_ctl_defaults(&c); T=0.5; bootui_ctl_init(&ops,&c);
  assert(bootui_ctl_owned());
  printf("boot\n"); run(1); bootui_ctl_stage(BUI_STAGE_DISC); run(1); bootui_ctl_stage(BUI_STAGE_GRAPHICS); run(2);
  for(unsigned i=1;i<=60;i++){ bootui_ctl_shader_compiled(i); run(0.4);} 
  bootui_ctl_stage(BUI_STAGE_GAME); run(3);
  /* pictures from the game arrive while owned: dropped */
  assert(bootui_ctl_present_filter()==1);
  cache=0.3f; bootui_ctl_game_ready(); run(1); cache=0.9f; run(1); cache=-1.f; run(1);
  printf("owned after ready: %d\n", bootui_ctl_owned()); assert(!bootui_ctl_owned());
  assert(bootui_ctl_present_filter()==0);
  printf("normal frames\n"); for(int i=0;i<120;i++){ bootui_ctl_present_filter(); bootui_ctl_tick(); T+=0.0167; }
  assert(!bootui_ctl_owned());
  printf("a long load in a menu\n"); run(2.5); assert(bootui_ctl_owned()); 
  bootui_ctl_shader_compiled(61); run(1);
  assert(bootui_ctl_present_filter()==1); for(int i=0;i<80;i++){ bootui_ctl_present_filter(); bootui_ctl_tick(); T+=0.0167; } printf("owned=%d\n",bootui_ctl_owned()); assert(!bootui_ctl_owned());
  printf("a hitch in a match\n"); bootui_ctl_scene(1); for(int i=0;i<10;i++){ bootui_ctl_present_filter(); bootui_ctl_tick(); T+=0.0167;} run(3); assert(!bootui_ctl_owned()); bootui_ctl_scene(0);
  printf("suspend gap\n"); T+=20; bootui_ctl_tick(); T+=0.033; bootui_ctl_tick(); assert(!bootui_ctl_owned());
  printf("error screen (save, continue)\n"); 
  /* error from another 'thread': emulate by ticking in sleep op */
  btn=0; { /* make sleep_ms tick the controller and press a button after 1.2 s */
    static int n; (void)n; }
  { int r=bootui_ctl_error(BUI_ERR_SAVE,"x",1,2.0); printf("timeout continue -> %d owned=%d\n",r,bootui_ctl_owned()); assert(r==BOOTUI_CONTINUE_TIMED_OUT && !bootui_ctl_owned()); }
  { int r=bootui_ctl_error(BUI_ERR_FATAL,"x",0,2.0); printf("fatal timeout -> %d\n",r); assert(r==0); }
  /* D68: error raised during ST_FADEOUT must never be overwritten when fadeout finishes */
  bootui_ctl_shutdown();
  bootui_ctl_defaults(&c); T=100.0; bootui_ctl_init(&ops,&c);
  cache=-1.f; bootui_ctl_game_ready();
  bootui_ctl_tick(); T+=0.40; bootui_ctl_tick(); /* in ST_FADEOUT, just before m.fade >= 255 */
  {
    int r=bootui_ctl_error(BUI_ERR_BAD_DISC,"truncated",0,1.5);
    printf("D68 error during fadeout -> %d owned=%d\n", r, bootui_ctl_owned());
    assert(r==0 && bootui_ctl_owned());
  }
  /* D112: keep_awake must stop calling power_tick after 300 s on a hung loading screen */
  bootui_ctl_shutdown();
  bootui_ctl_defaults(&c); T=200.0; powers=0; bootui_ctl_init(&ops,&c);
  run(310.0);
  {
    int p_at_310 = powers;
    run(60.0);
    printf("D112 power ticks at 310s=%d at 370s=%d\n", p_at_310, powers);
    assert(p_at_310 > 200 && p_at_310 <= 305);
    assert(powers == p_at_310);
  }
  printf("frames shown %u power ticks %d\n", bootui_ctl_frames_shown(), powers);
  return 0; }
