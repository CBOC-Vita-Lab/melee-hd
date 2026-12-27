#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <psp2/ctrl.h>
#include "pad_stick.h"
#include "pad_mapping.h"
int main(int argc,char**argv){
  MeleePadStickCfg c={1,3,5,4,1};
  int ox,oy,fails=0;
  printf("== table: raw (x,y) -> GC main stick (default cfg), circle sweep radius 111\n angle  raw(x,y)      gc(x,y)   |gc|\n");
  for(int a=0;a<=90;a+=5){ int x=lround(111*cos(a*M_PI/180)),y=lround(111*sin(a*M_PI/180));
    melee_pad_stick_map(&c,x,y,80,&ox,&oy); printf(" %3d   (%4d,%4d)   (%3d,%3d)   %.1f\n",a,x,y,ox,oy,sqrt(ox*ox+oy*oy)); }
  printf("== along +x (y=0), main\n raw gc :");
  int xs[]={0,6,12,13,20,40,60,80,100,111,127};
  for(unsigned i=0;i<sizeof xs/sizeof*xs;i++){melee_pad_stick_map(&c,xs[i],0,80,&ox,&oy);printf(" %d->%d",xs[i],ox);} printf("\n");
  printf("== C-stick (72): ");
  for(unsigned i=0;i<sizeof xs/sizeof*xs;i++){melee_pad_stick_map(&c,xs[i],0,72,&ox,&oy);printf(" %d->%d",xs[i],ox);} printf("\n");
  printf("== notch: raw (111,y): ");
  for(int y=0;y<=14;y+=2){melee_pad_stick_map(&c,111,y,80,&ox,&oy);printf(" y%d->(%d,%d)",y,ox,oy);} printf("\n");
  /* invariants over the whole raw square */
  int maxr=0; for(int x=-127;x<=127;x++)for(int y=-127;y<=127;y++){
    for(int g=0;g<2;g++){c.gate=g; melee_pad_stick_map(&c,x,y,80,&ox,&oy);
      if(abs(ox)>80||abs(oy)>80){fails++;printf("A %d %d\n",x,y);}
      /* sign symmetry */
      int sx,sy; melee_pad_stick_map(&c,-x,-y,80,&sx,&sy); if(sx!=-ox||sy!=-oy){fails++; if(fails<5)printf("S %d %d\n",x,y);}
      if(g==1){ double r=sqrt(ox*ox+oy*oy); int rr=(int)ceil(r); if(rr>maxr)maxr=rr; /* octagon: |gc| <= 80 */ if(r>81.0){fails++; if(fails<8)printf("R %d %d -> %d %d\n",x,y,ox,oy);} }
    }}
  c.gate=1;
  melee_pad_stick_map(&c,111,0,80,&ox,&oy); if(ox!=80||oy!=0)fails++;
  melee_pad_stick_map(&c,0,-111,80,&ox,&oy); if(ox!=0||oy!=-80)fails++;
  melee_pad_stick_map(&c,78,78,80,&ox,&oy); printf("diag (78,78)->(%d,%d)\n",ox,oy);
  melee_pad_stick_map(&c,102,42,80,&ox,&oy); printf("22.5deg r=110 (102,42)->(%d,%d) |%.1f| (octagon apothem 73.9)\n",ox,oy,sqrt(ox*ox+oy*oy));
  printf("light shield values: "); for(int s=1;s<=10;s++)printf("%d ",melee_pad_light_shield_value(s)); printf("\n");
  { /* pad_mapping.h: light shield is optional and bindable */
    uint8_t m[MELEE_VITA_BUTTON_COUNT], v2[MELEE_VITA_V2_BUTTON_COUNT];
    melee_vita_pad_mapping_defaults(m);
    if(!melee_vita_pad_mapping_valid(m)) fails++;
    if(m[MELEE_VITA_BUTTON_L2]!=MELEE_VITA_ACTION_LIGHT_SHIELD) fails++;
    if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_REAR_LEFT,MELEE_VITA_ACTION_LIGHT_SHIELD)) fails++;
    if(m[MELEE_VITA_BUTTON_REAR_LEFT]!=MELEE_VITA_ACTION_LIGHT_SHIELD||m[MELEE_VITA_BUTTON_L2]!=MELEE_VITA_ACTION_UNBOUND) {fails++; printf("LS move %d %d\n",m[12],m[8]);}
    if(!melee_vita_pad_mapping_clear(m,MELEE_VITA_BUTTON_REAR_LEFT)||!melee_vita_pad_mapping_valid(m)) fails++;
    if(melee_vita_pad_mapping_clear(m,MELEE_VITA_BUTTON_CROSS)) fails++;
    /* a required action may move onto a free button (Z to a rear half); the old button is simply left unbound */
    if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_REAR_RIGHT,MELEE_VITA_ACTION_Z)||m[MELEE_VITA_BUTTON_REAR_RIGHT]!=MELEE_VITA_ACTION_Z||m[MELEE_VITA_BUTTON_SELECT]!=MELEE_VITA_ACTION_UNBOUND||!melee_vita_pad_mapping_valid(m)) fails++;
    /* the light shield cannot take over a button that holds a required action */
    if(melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CIRCLE,MELEE_VITA_ACTION_LIGHT_SHIELD)&&m[MELEE_VITA_BUTTON_CIRCLE]==MELEE_VITA_ACTION_LIGHT_SHIELD) fails++;
    melee_vita_pad_mapping_defaults(m);
    if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CROSS,MELEE_VITA_ACTION_B)||m[0]!=MELEE_VITA_ACTION_B||m[1]!=MELEE_VITA_ACTION_A) fails++;
    for(int i=0;i<MELEE_VITA_V2_BUTTON_COUNT;i++) v2[i]=i<8?i:MELEE_VITA_ACTION_UNBOUND;
    if(!melee_vita_pad_mapping_migrate_v2(m,v2)||m[MELEE_VITA_BUTTON_REAR_RIGHT]!=MELEE_VITA_ACTION_UNBOUND) fails++;
  }
  { /* snapback filter: release traces vs deliberate reversals (x only, main range 80) */
    static const int rel[]  = {80,80,40,-35,-20,0,0};   /* release with overshoot: -35 and -20 are springback */
    static const int slow[] = {80,60,30,0,0,0,0};        /* slow release: nothing to filter */
    static const int rev[]  = {80,80,-70,-80,-80,0,0};   /* deliberate reversal: -70 is a real push */
    static const int pivot[]= {80,80,-30,-80,-80,0,0};   /* weak first sample of a reversal: the one known cost (held for 1 frame) */
    const int* tr[4]={rel,slow,rev,pivot}; const char* nm[4]={"release","slow","reverse","pivot"};
    for(int n=1;n<=2;n++) for(int k=0;k<4;k++){
      MeleePadSnap st={0,0,0,0}; int changed=0; printf("snapback n=%d %-8s:",n,nm[k]);
      for(int i=0;i<7;i++){ int fx,fy; melee_pad_snap_filter(&st,n,80,tr[k][i],0,&fx,&fy); printf(" %d",fx); if(fx!=tr[k][i])changed++; }
      printf("   (%d changed)\n",changed);
      if(k==1&&changed) fails++; if(k==2&&changed) fails++; if(k==0&&changed==0) fails++;
    }
    for(int x=-80;x<=80;x++){ MeleePadSnap st={0,0,0,0}; int fx,fy; melee_pad_snap_filter(&st,0,80,x,0,&fx,&fy); if(fx!=x) fails++; }
  }
  { /* device defaults and presets: every required action bound once, PS TV leaves SELECT free and never uses the rear panel, a handheld
     * layout never needs L2/R2/L3/R3 (they exist only on a plugin pad), and the Button Layout screen's binds swap both ways. */
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    for(int tv=0;tv<2;tv++){
      melee_vita_pad_mapping_defaults_for_device(m,tv);
      if(!melee_vita_pad_mapping_valid(m)){fails++;printf("defaults tv=%d invalid\n",tv);}
      for(int a=0;a<MELEE_VITA_ACTION_REQUIRED_COUNT;a++){ int n=0; for(int i=0;i<MELEE_VITA_BUTTON_COUNT;i++) if(m[i]==a) n++; if(n!=1){fails++;printf("defaults tv=%d action %d bound %d times\n",tv,a,n);} }
      if(tv&&m[MELEE_VITA_BUTTON_SELECT]!=MELEE_VITA_ACTION_UNBOUND){fails++;printf("PS TV SELECT bound\n");}
      if(melee_vita_pad_preset_match(m,tv)!=0){fails++;printf("defaults tv=%d are not preset 0\n",tv);}
      if(melee_vita_pad_preset_count(tv)!=(tv?2:4)) fails++;
      for(int k=0;k<melee_vita_pad_preset_count(tv);k++){
        uint8_t p[MELEE_VITA_BUTTON_COUNT];
        if(!melee_vita_pad_preset_mapping(p,tv,k)){fails++;printf("preset tv=%d %d invalid\n",tv,k);continue;}
        if(melee_vita_pad_preset_match(p,tv)!=k){fails++;printf("preset tv=%d %d not distinct\n",tv,k);}
        for(int i=0;i<MELEE_VITA_BUTTON_COUNT;i++){
          if(p[i]==MELEE_VITA_ACTION_UNBOUND) continue;
          if(tv&&(i==MELEE_VITA_BUTTON_REAR_LEFT||i==MELEE_VITA_BUTTON_REAR_RIGHT)){fails++;printf("PS TV preset %d uses rear\n",k);}
          if(!tv&&i>=MELEE_VITA_BUTTON_L2&&i<=MELEE_VITA_BUTTON_R3){fails++;printf("handheld preset %d needs L2-R3\n",k);}
        }
        if(tv&&p[MELEE_VITA_BUTTON_SELECT]!=MELEE_VITA_ACTION_UNBOUND){fails++;printf("PS TV preset %d binds SELECT\n",k);}
        printf("preset %s %-13s:",tv?"pstv":"hh",melee_vita_pad_preset_name(tv,k)); for(int i=0;i<MELEE_VITA_BUTTON_COUNT;i++) printf(" %d",p[i]==MELEE_VITA_ACTION_UNBOUND?-1:p[i]); printf("\n");
      }
      if(melee_vita_pad_preset_mapping(m,tv,melee_vita_pad_preset_count(tv))) fails++;
    }
    melee_vita_pad_preset_mapping(m,0,MELEE_VITA_PRESET_HANDHELD_COMPETITIVE);
    if(m[MELEE_VITA_BUTTON_R]!=MELEE_VITA_ACTION_Z||m[MELEE_VITA_BUTTON_L]!=MELEE_VITA_ACTION_L||m[MELEE_VITA_BUTTON_REAR_RIGHT]!=MELEE_VITA_ACTION_UNBOUND) fails++;
    melee_vita_pad_preset_mapping(m,0,MELEE_VITA_PRESET_HANDHELD_REAR_Z);
    if(m[MELEE_VITA_BUTTON_REAR_RIGHT]!=MELEE_VITA_ACTION_Z||m[MELEE_VITA_BUTTON_SELECT]!=MELEE_VITA_ACTION_UNBOUND) fails++;
    melee_vita_pad_preset_mapping(m,1,MELEE_VITA_PRESET_PSTV_GAMECUBE);
    if(m[MELEE_VITA_BUTTON_SQUARE]!=MELEE_VITA_ACTION_B||m[MELEE_VITA_BUTTON_CIRCLE]!=MELEE_VITA_ACTION_X||m[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_A) fails++;
    /* remapper: Attack onto Circle (B's button) and back, Special onto Cross, on both devices (handheld: from Classic, where Cross is A) */
    for(int tv=0;tv<2;tv++){
      if(tv) melee_vita_pad_mapping_defaults_for_device(m,tv); else melee_vita_pad_mapping_classic_handheld(m);
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CIRCLE,MELEE_VITA_ACTION_A)||m[MELEE_VITA_BUTTON_CIRCLE]!=MELEE_VITA_ACTION_A||m[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_B) {fails++;printf("swap A->Circle tv=%d\n",tv);}
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CIRCLE,MELEE_VITA_ACTION_B)||m[MELEE_VITA_BUTTON_CIRCLE]!=MELEE_VITA_ACTION_B||m[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_A) {fails++;printf("swap back tv=%d\n",tv);}
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CROSS,MELEE_VITA_ACTION_B)||m[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_B||m[MELEE_VITA_BUTTON_CIRCLE]!=MELEE_VITA_ACTION_A) {fails++;printf("swap B->Cross tv=%d\n",tv);}
      /* a required action cannot take START's button away without giving START somewhere: swapped, never dropped */
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_START,MELEE_VITA_ACTION_A)||!melee_vita_pad_mapping_valid(m)) fails++;
    }
    { /* the light shield on a front button of the handheld: it takes a jump, never anything else, and the jump can come back */
      melee_vita_pad_mapping_defaults_handheld(m);
      if(melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_SELECT,MELEE_VITA_ACTION_LIGHT_SHIELD)||melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_SQUARE,MELEE_VITA_ACTION_LIGHT_SHIELD)){fails++;printf("light shield took a needed action\n");}
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_TRIANGLE,MELEE_VITA_ACTION_LIGHT_SHIELD)||m[MELEE_VITA_BUTTON_TRIANGLE]!=MELEE_VITA_ACTION_LIGHT_SHIELD||!melee_vita_pad_mapping_valid(m)){fails++;printf("light shield on Triangle\n");}
      if(melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CROSS,MELEE_VITA_ACTION_Y)){fails++;printf("the last jump was given up\n");}
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_SELECT,MELEE_VITA_ACTION_LIGHT_SHIELD)||m[MELEE_VITA_BUTTON_TRIANGLE]!=MELEE_VITA_ACTION_L){fails++;printf("light shield swap\n");}
      { uint8_t f[64], o[MELEE_VITA_BUTTON_COUNT]; uint32_t mg=MELEE_VITA_PAD_CONFIG_MAGIC, vr=3; memcpy(f,&mg,4); memcpy(f+4,&vr,4); memcpy(f+8,m,14);
        if(melee_vita_pad_config_parse(f,22,false,o)!=MELEE_VITA_PAD_CONFIG_UPGRADED||memcmp(o,m,sizeof m)){fails++;printf("layout with one jump not kept\n");} }
      if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_SELECT,MELEE_VITA_ACTION_Y)||!melee_vita_pad_mapping_valid(m)||m[MELEE_VITA_BUTTON_SELECT]!=MELEE_VITA_ACTION_Y){fails++;printf("jump back\n");}
      m[MELEE_VITA_BUTTON_CROSS]=m[MELEE_VITA_BUTTON_SELECT]=MELEE_VITA_ACTION_UNBOUND; if(melee_vita_pad_mapping_valid(m)){fails++;printf("no jump at all is valid\n");}
    }
    /* Brawler: Attack back onto Cross swaps Jump (X) onto Square */
    melee_vita_pad_mapping_defaults_handheld(m);
    if(!melee_vita_pad_mapping_assign(m,MELEE_VITA_BUTTON_CROSS,MELEE_VITA_ACTION_A)||m[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_A||m[MELEE_VITA_BUTTON_SQUARE]!=MELEE_VITA_ACTION_X) {fails++;printf("brawler swap\n");}
  }
  { /* Brawler handheld default (Dec 2026): exact layout, the Classic preset is the old default, the menu buttons confirm with Cross */
    uint8_t m[MELEE_VITA_BUTTON_COUNT], c[MELEE_VITA_BUTTON_COUNT], k[MELEE_VITA_BUTTON_COUNT];
    static const uint8_t brawler[MELEE_VITA_BUTTON_COUNT]={MELEE_VITA_ACTION_X,MELEE_VITA_ACTION_B,MELEE_VITA_ACTION_A,MELEE_VITA_ACTION_Y,
      MELEE_VITA_ACTION_Z,MELEE_VITA_ACTION_R,MELEE_VITA_ACTION_L,MELEE_VITA_ACTION_START,255,255,255,255,255,255};
    static const uint8_t classic[MELEE_VITA_BUTTON_COUNT]={MELEE_VITA_ACTION_A,MELEE_VITA_ACTION_B,MELEE_VITA_ACTION_X,MELEE_VITA_ACTION_Y,
      MELEE_VITA_ACTION_L,MELEE_VITA_ACTION_R,MELEE_VITA_ACTION_Z,MELEE_VITA_ACTION_START,255,255,255,255,255,255};
    melee_vita_pad_mapping_defaults_handheld(m);
    if(memcmp(m,brawler,sizeof m)){fails++;printf("handheld default is not Brawler\n");}
    melee_vita_pad_mapping_classic_handheld(c);
    if(memcmp(c,classic,sizeof c)){fails++;printf("classic changed\n");}
    melee_vita_pad_preset_mapping(k,false,MELEE_VITA_PRESET_HANDHELD_CLASSIC);
    if(memcmp(k,classic,sizeof k)||melee_vita_pad_preset_match(classic,false)!=MELEE_VITA_PRESET_HANDHELD_CLASSIC){fails++;printf("Classic preset\n");}
    if(melee_vita_pad_preset_match(brawler,false)!=MELEE_VITA_PRESET_HANDHELD_DEFAULT||strcmp(melee_vita_pad_preset_name(false,1),"CLASSIC")) fails++;
    melee_vita_pad_mapping_menu_handheld(k);
    if(k[MELEE_VITA_BUTTON_CROSS]!=MELEE_VITA_ACTION_A||k[MELEE_VITA_BUTTON_CIRCLE]!=MELEE_VITA_ACTION_B||!melee_vita_pad_mapping_valid(k)){fails++;printf("menu buttons\n");}
    /* PS TV defaults unchanged */
    melee_vita_pad_mapping_defaults_pstv(m);
    { static const uint8_t tvd[MELEE_VITA_BUTTON_COUNT]={0,1,2,3,MELEE_VITA_ACTION_LIGHT_SHIELD,MELEE_VITA_ACTION_Z,255,MELEE_VITA_ACTION_START,
        MELEE_VITA_ACTION_L,MELEE_VITA_ACTION_R,255,255,255,255};
      if(memcmp(m,tvd,sizeof m)){fails++;printf("PS TV defaults changed\n");} }
  }
  { /* control-settings.bin: versions 1-4, the old handheld default moves to Brawler, anything the player chose is kept */
    uint8_t f[64], out[MELEE_VITA_BUTTON_COUNT], brawler[MELEE_VITA_BUTTON_COUNT], classic[MELEE_VITA_BUTTON_COUNT], combined[MELEE_VITA_BUTTON_COUNT], x[MELEE_VITA_BUTTON_COUNT];
    uint32_t magic=MELEE_VITA_PAD_CONFIG_MAGIC, ver; size_t n; int r;
    melee_vita_pad_mapping_defaults_handheld(brawler); melee_vita_pad_mapping_classic_handheld(classic); melee_vita_pad_mapping_defaults(combined);
#define MK(V,MAP,CNT) do{ ver=(V); memcpy(f,&magic,4); memcpy(f+4,&ver,4); memcpy(f+8,(MAP),(CNT)); n=8+(CNT); }while(0)
#define EXPECT(TV,RES,MAP,WHAT) do{ memset(out,0xEE,sizeof out); r=melee_vita_pad_config_parse(f,n,(TV),out); \
      const uint8_t* want_=(MAP); if(r!=(RES)||(want_&&memcmp(out,want_,MELEE_VITA_BUTTON_COUNT))){fails++;printf("config: %s -> %d\n",WHAT,r);} else printf("config ok: %s\n",WHAT); }while(0)
    /* v3 (1.0 and the release candidates): old default -> new default; Classic + L2 light shield (first controls release) too */
    MK(3,classic,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v3 old default migrates");
    MK(3,combined,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v3 combined default migrates");
    /* v3 custom layouts are kept exactly */
    memcpy(x,classic,14); x[MELEE_VITA_BUTTON_CROSS]=MELEE_VITA_ACTION_B; x[MELEE_VITA_BUTTON_CIRCLE]=MELEE_VITA_ACTION_A;
    MK(3,x,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v3 custom (A/B swapped) kept");
    memcpy(x,classic,14); x[MELEE_VITA_BUTTON_REAR_LEFT]=MELEE_VITA_ACTION_LIGHT_SHIELD;
    MK(3,x,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v3 classic + rear light shield kept");
    melee_vita_pad_preset_mapping(x,false,MELEE_VITA_PRESET_HANDHELD_COMPETITIVE);
    MK(3,x,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v3 Competitive kept");
    melee_vita_pad_preset_mapping(x,false,MELEE_VITA_PRESET_HANDHELD_REAR_Z);
    MK(3,x,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v3 Rear Grab kept");
    /* v3 as 1.0 wrote it: 22 bytes + 2 bytes of struct padding (24) */
    MK(3,classic,14); f[22]=0xAB; f[23]=0xCD; n=24; EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v3 padded (24 B) old default migrates");
    memcpy(x,classic,14); x[MELEE_VITA_BUTTON_R]=MELEE_VITA_ACTION_Z; x[MELEE_VITA_BUTTON_SELECT]=MELEE_VITA_ACTION_R;
    MK(3,x,14); f[22]=f[23]=0; n=24; EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v3 padded (24 B) custom kept");
    MK(4,brawler,14); f[22]=f[23]=0; n=24; EXPECT(false,MELEE_VITA_PAD_CONFIG_CURRENT,brawler,"v4 padded accepted");
    /* v4: used as stored, Classic chosen after the update stays Classic */
    MK(4,classic,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_CURRENT,classic,"v4 Classic kept");
    MK(4,brawler,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_CURRENT,brawler,"v4 Brawler");
    /* v2 (12 buttons) */
    MK(2,classic,12); EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v2 old default migrates");
    MK(2,combined,12); EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v2 combined default migrates");
    memcpy(x,combined,14); x[MELEE_VITA_BUTTON_SQUARE]=MELEE_VITA_ACTION_Y; x[MELEE_VITA_BUTTON_TRIANGLE]=MELEE_VITA_ACTION_X;
    MK(2,x,12); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v2 custom kept (rear unbound)");
    /* v1 (8 buttons; the tail is the combined default's) */
    MK(1,classic,8); EXPECT(false,MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,brawler,"v1 old default migrates");
    memcpy(x,combined,14); x[MELEE_VITA_BUTTON_L]=MELEE_VITA_ACTION_Z; x[MELEE_VITA_BUTTON_SELECT]=MELEE_VITA_ACTION_L;
    MK(1,x,8); EXPECT(false,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"v1 custom kept");
    /* PS TV: defaults unchanged, nothing migrates */
    melee_vita_pad_mapping_defaults_pstv(x);
    MK(3,x,14); EXPECT(true,MELEE_VITA_PAD_CONFIG_UPGRADED,x,"PS TV v3 default kept");
    MK(3,classic,14); EXPECT(true,MELEE_VITA_PAD_CONFIG_UPGRADED,classic,"PS TV v3 classic kept");
    MK(1,classic,8); EXPECT(true,MELEE_VITA_PAD_CONFIG_UPGRADED,combined,"PS TV v1 keeps the v1 migration");
    /* damaged files */
    MK(3,classic,14); f[0]^=1; EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"bad magic");
    MK(3,classic,14); n=21; EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"short v3");
    MK(3,classic,14); n=23; EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"odd-size v3");
    MK(3,classic,14); n=25; EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"long v3");
    MK(2,classic,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"v2 of v3 size");
    MK(5,classic,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"unknown version");
    memcpy(x,classic,14); x[MELEE_VITA_BUTTON_SELECT]=MELEE_VITA_ACTION_A; /* A twice, Z nowhere */
    MK(3,x,14); EXPECT(false,MELEE_VITA_PAD_CONFIG_BAD,NULL,"invalid layout");
    if(MELEE_VITA_PAD_CONFIG_BYTES!=22) fails++;
#undef MK
#undef EXPECT
  }
  { /* rumble: DS4 linear; DS3 strength 1 pulses the small motor, 2 holds it, 3+ adds the large one (>= 0x40) */
    uint8_t sm,lg; int on=0;
    for(unsigned f=0;f<64;f++){ melee_vita_pad_rumble_level(1,true,f,&sm,&lg); if(lg) fails++; on+=sm; }
    if(on!=64*3/8){fails++;printf("DS3 pulse duty %d/64\n",on);}
    melee_vita_pad_rumble_level(2,true,5,&sm,&lg); if(sm!=1||lg!=0) fails++;
    for(unsigned s=3;s<=10;s++){ melee_vita_pad_rumble_level(s,true,0,&sm,&lg); if(sm!=1||lg<0x40) {fails++;printf("DS3 s%u %u %u\n",s,sm,lg);} }
    for(unsigned s=0;s<=10;s++){ melee_vita_pad_rumble_level(s,false,0,&sm,&lg); if(sm!=s*25||lg!=s*25) fails++; }
    melee_vita_pad_rumble_level(0,true,0,&sm,&lg); if(sm||lg) fails++;
  }
  { /* Real VitaSDK shoulder bitmasks & handheld normalization (Grab/Shield regression guard) */
    uint8_t brawler[MELEE_VITA_BUTTON_COUNT], menu_map[MELEE_VITA_BUTTON_COUNT];
    uint32_t const ext_bits = (uint32_t)(SCE_CTRL_L2 | SCE_CTRL_R2 | SCE_CTRL_L3 | SCE_CTRL_R3);
    /* Mirror pad.c's physical button -> SceCtrl table and action -> PAD_* bits */
    static const uint32_t k_phys[MELEE_VITA_BUTTON_COUNT] = {
      SCE_CTRL_CROSS, SCE_CTRL_CIRCLE, SCE_CTRL_SQUARE, SCE_CTRL_TRIANGLE,
      SCE_CTRL_L1, SCE_CTRL_R1, SCE_CTRL_SELECT, SCE_CTRL_START,
      SCE_CTRL_L2, SCE_CTRL_R2, SCE_CTRL_L3, SCE_CTRL_R3, 0, 0
    };
    static const uint16_t k_gc[MELEE_VITA_ACTION_COUNT] = {
      0x0100, /* A */ 0x0200, /* B */ 0x0400, /* X */ 0x0800, /* Y */
      0x0040, /* L */ 0x0020, /* R */ 0x0010, /* Z */ 0x1000, /* START */ 0
    };
    if (SCE_CTRL_L2 != SCE_CTRL_LTRIGGER || SCE_CTRL_L2 != 0x100u ||
        SCE_CTRL_R2 != SCE_CTRL_RTRIGGER || SCE_CTRL_R2 != 0x200u ||
        SCE_CTRL_L1 != 0x400u || SCE_CTRL_R1 != 0x800u) {
      fails++; printf("VitaSDK shoulder bitmasks mismatch\n");
    }
    melee_vita_pad_mapping_defaults_handheld(brawler);
    melee_vita_pad_mapping_menu_handheld(menu_map);
    /* Pure handheld (!ext_pad): LTRIGGER (0x100) OR L1 (0x400) -> Z in Brawler match, L in menu, zero ext_seen */
    {
      const uint32_t l_inputs[3] = { SCE_CTRL_LTRIGGER, SCE_CTRL_L1, SCE_CTRL_LTRIGGER | SCE_CTRL_L1 };
      for (int t = 0; t < 3; ++t) {
        uint32_t norm = melee_pad_handheld_normalize_shoulders(
            l_inputs[t], 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
        uint16_t gc_match = 0, gc_menu = 0;
        if ((norm & ext_bits) != 0u) { fails++; printf("pure hh L input %d tripped ext_bits 0x%x\n", t, norm); }
        if (norm != SCE_CTRL_L1) { fails++; printf("pure hh L input %d norm=0x%x\n", t, norm); }
        for (int i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
          if (k_phys[i] && (norm & k_phys[i])) {
            if (brawler[i] < MELEE_VITA_ACTION_COUNT) gc_match |= k_gc[brawler[i]];
            if (menu_map[i] < MELEE_VITA_ACTION_COUNT) gc_menu |= k_gc[menu_map[i]];
          }
        }
        if (gc_match != 0x0010u /* PAD_TRIGGER_Z */) { fails++; printf("pure hh L match gc=0x%x (want Z)\n", gc_match); }
        if (gc_menu != 0x0040u /* PAD_TRIGGER_L */) { fails++; printf("pure hh L menu gc=0x%x (want L)\n", gc_menu); }
      }
    }
    /* Pure handheld (!ext_pad): RTRIGGER (0x200) OR R1 (0x800) -> PAD_TRIGGER_R in both Brawler match and menu, zero ext_seen */
    {
      const uint32_t r_inputs[3] = { SCE_CTRL_RTRIGGER, SCE_CTRL_R1, SCE_CTRL_RTRIGGER | SCE_CTRL_R1 };
      for (int t = 0; t < 3; ++t) {
        uint32_t norm = melee_pad_handheld_normalize_shoulders(
            r_inputs[t], 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
        uint16_t gc_match = 0, gc_menu = 0;
        if ((norm & ext_bits) != 0u) { fails++; printf("pure hh R input %d tripped ext_bits 0x%x\n", t, norm); }
        if (norm != SCE_CTRL_R1) { fails++; printf("pure hh R input %d norm=0x%x\n", t, norm); }
        for (int i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
          if (k_phys[i] && (norm & k_phys[i])) {
            if (brawler[i] < MELEE_VITA_ACTION_COUNT) gc_match |= k_gc[brawler[i]];
            if (menu_map[i] < MELEE_VITA_ACTION_COUNT) gc_menu |= k_gc[menu_map[i]];
          }
        }
        if (gc_match != 0x0020u /* PAD_TRIGGER_R */) { fails++; printf("pure hh R match gc=0x%x (want R)\n", gc_match); }
        if (gc_menu != 0x0020u /* PAD_TRIGGER_R */) { fails++; printf("pure hh R menu gc=0x%x (want R)\n", gc_menu); }
      }
    }
    /* Paired external DS3/DS4 on handheld (has_ext_pad=1): preserve L2/R2 distinct from L1/R1 */
    {
      uint32_t norm_l2 = melee_pad_handheld_normalize_shoulders(
          SCE_CTRL_L2, 1, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
      uint32_t norm_r2 = melee_pad_handheld_normalize_shoulders(
          SCE_CTRL_R2, 1, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
      if (norm_l2 != SCE_CTRL_L2 || (norm_l2 & SCE_CTRL_L1) != 0u || (norm_l2 & ext_bits) == 0u) {
        fails++; printf("ext pad L2 not preserved: 0x%x\n", norm_l2);
      }
      if (norm_r2 != SCE_CTRL_R2 || (norm_r2 & SCE_CTRL_R1) != 0u || (norm_r2 & ext_bits) == 0u) {
        fails++; printf("ext pad R2 not preserved: 0x%x\n", norm_r2);
      }
    }
  }
  { /* Double-poll 30 Hz edge accumulate + consume-on-read (zero dropped edges, zero double-fires) */
    uint32_t const sh_mask = (uint32_t)(SCE_CTRL_L1 | SCE_CTRL_R1);
    uint32_t accum = 0, prev = 0;
    uint32_t e0, e1;
    /* Case A: press arrives on poll #1 (odd refresh latch), held on poll #2 (even refresh) */
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1);
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1);
    e0 = melee_pad_edge_consume(&accum, sh_mask); /* Tick 0 */
    e1 = melee_pad_edge_consume(&accum, sh_mask); /* Tick 1 */
    if (e0 != SCE_CTRL_L1 || e1 != 0u) { fails++; printf("30Hz edge Case A: e0=0x%x e1=0x%x\n", e0, e1); }
    /* Release both polls */
    melee_pad_edge_accumulate(&accum, &prev, 0u);
    melee_pad_edge_accumulate(&accum, &prev, 0u);
    if (melee_pad_edge_consume(&accum, sh_mask) != 0u) { fails++; printf("30Hz edge release fired\n"); }
    /* Case B: press arrives on poll #2 only (even refresh) */
    melee_pad_edge_accumulate(&accum, &prev, 0u);
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_R1);
    e0 = melee_pad_edge_consume(&accum, sh_mask); /* Tick 0 */
    e1 = melee_pad_edge_consume(&accum, sh_mask); /* Tick 1 */
    if (e0 != SCE_CTRL_R1 || e1 != 0u) { fails++; printf("30Hz edge Case B: e0=0x%x e1=0x%x\n", e0, e1); }
    /* Case C: L1 on poll #1 AND R1 on poll #2 (both preserved, consumed once) */
    accum = 0; prev = 0;
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1);
    melee_pad_edge_accumulate(&accum, &prev, SCE_CTRL_L1 | SCE_CTRL_R1);
    e0 = melee_pad_edge_consume(&accum, sh_mask);
    e1 = melee_pad_edge_consume(&accum, sh_mask);
    if (e0 != (SCE_CTRL_L1 | SCE_CTRL_R1) || e1 != 0u) { fails++; printf("30Hz edge Case C: e0=0x%x e1=0x%x\n", e0, e1); }
  }
  { /* Handheld offline menu stick map: exact user deadzone (raw <= 12 -> 0), responsive ramp (raw == 30 -> >= 30), symmetric & bounded */
    MeleePadStickCfg mc = { 1, 3, 5, 4, 0 };
    int mx, my;
    /* Exact user deadzone (raw_dz = 12 at default deadzone = 3): zero output anywhere within r <= 12 (zero drift in Credits/Trophy camera) */
    for (int raw = 0; raw <= 12; raw++) {
      melee_pad_stick_map_menu(&mc, raw, 0, 80, &mx, &my);
      if (mx != 0 || my != 0) { fails++; printf("menu stick deadzone failed at raw %d: (%d,%d)\n", raw, mx, my); }
      melee_pad_stick_map_menu(&mc, 0, -raw, 80, &mx, &my);
      if (mx != 0 || my != 0) { fails++; printf("menu stick deadzone failed at -raw %d: (%d,%d)\n", raw, mx, my); }
    }
    /* Menu navigation threshold (adc_th = 30) reached at ~27% throw (raw 30 out of 111) */
    melee_pad_stick_map_menu(&mc, 30, 0, 80, &mx, &my);
    if (mx < 30) { fails++; printf("menu stick at raw 30 too low: %d\n", mx); }
    melee_pad_stick_map_menu(&mc, 60, 0, 80, &mx, &my);
    if (mx != 80 || my != 0) { fails++; printf("menu stick full throw at 60: (%d,%d)\n", mx, my); }
    melee_pad_stick_map_menu(&mc, 70, 0, 80, &mx, &my);
    if (mx != 80 || my != 0) { fails++; printf("menu stick full throw at 70: (%d,%d)\n", mx, my); }
    for (int x = -127; x <= 127; x += 3) for (int y = -127; y <= 127; y += 3) {
      int sx, sy;
      melee_pad_stick_map_menu(&mc, x, y, 80, &mx, &my);
      melee_pad_stick_map_menu(&mc, -x, -y, 80, &sx, &sy);
      if (abs(mx) > 80 || abs(my) > 80 || sx != -mx || sy != -my) {
        fails++; if (fails < 10) printf("menu stick inv (%d,%d) -> (%d,%d) vs (%d,%d)\n", x, y, mx, my, sx, sy);
      }
    }
  }
  printf("invariant failures: %d  max |gc| %d\n",fails,maxr);
  return fails!=0;
}
