/* sd-amigaos/sound.c on the real AHI, on a 68k: plays a tone like the emulator does.
 * snd68.c is sound.c without the includes of E-UAE. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/timer.h>
typedef unsigned char uae_u8;typedef unsigned short uae_u16;typedef short uae_s16;typedef unsigned int uae_u32;typedef int uae_s32;
typedef unsigned long frame_time_t;
struct uae_prefs{int sound_freq,sound_stereo,sound_latency,produce_sound;} currprefs,changed_prefs;
int sound_available;void(*sample_handler)(void);void(*sound_poll_hook)(void);unsigned obtainedfreq;volatile frame_time_t vsyncmintime;
void init_sound_table16(void){}void sample16s_handler(void){}void sample16_handler(void){}
#define STATIC_INLINE static inline
#define DEFAULT_SOUND_FREQ 44100
struct Device*TimerBase;static struct timerequest tr;static ULONG efreq;
static frame_time_t uae_gethrtime(void){struct EClockVal v;ReadEClock(&v);return v.ev_lo;}
#define uae_gethrtimebase() efreq
static void uae_msleep(int m){Delay(1);}
static FILE*lg;
static void write_log(const char*f,...){va_list a;va_start(a,f);vfprintf(lg,f,a);va_end(a);fflush(lg);}
static void cfgfile_write(FILE*f,const char*x,...){va_list a;va_start(a,x);vfprintf(f,x,a);va_end(a);}
static int cfgfile_string(const char*o,const char*v,const char*n,char*l,int m){return 0;}
void close_sound(void);
#include "snd68.c"
int main(int c,char**v){int i,k,n=atoi(v[2]),fr=0;static const short sine[100]={0,1256,2507,3748,4974,6180,7362,8516,9635,10717,11756,12748,13691,14579,15410,16180,16887,17526,18097,18596,19021,19372,19646,19842,19961,20000,19961,19842,19646,19372,19021,18596,18097,17526,16887,16180,15410,14579,13691,12748,11756,10717,9635,8516,7362,6180,4974,3748,2507,1256,0,-1256,-2507,-3748,-4974,-6180,-7362,-8516,-9635,-10717,-11756,-12748,-13691,-14579,-15410,-16180,-16887,-17526,-18097,-18596,-19021,-19372,-19646,-19842,-19961,-20000,-19961,-19842,-19646,-19372,-19021,-18596,-18097,-17526,-16887,-16180,-15410,-14579,-13691,-12748,-11756,-10717,-9635,-8516,-7362,-6180,-4974,-3748,-2507,-1256};
 lg=fopen("SYS:t/ahi.log","a");OpenDevice("timer.device",UNIT_VBLANK,(void*)&tr,0);TimerBase=tr.tr_node.io_Device;{struct EClockVal e;efreq=ReadEClock(&e);}
 currprefs.sound_freq=44100;currprefs.sound_stereo=1;currprefs.sound_latency=200;
 write_log("== %s\n",v[1]);
 if(strcmp(v[1],"scan"))parse_mode(v[1]);
 else{struct MsgPort*p=CreateMsgPort();struct AHIRequest*q=(void*)CreateIORequest(p,sizeof*q);ULONG id=AHI_INVALID_ID;q->ahir_Version=4;
  if(OpenDevice("ahi.device",AHI_NO_UNIT,(void*)q,0)){write_log("no ahi\n");return 0;}AHIBase=(void*)q->ahir_Std.io_Device;
  {struct Library*l=OpenLibrary("iffparse.library",37);write_log("iff %lx ahi %d.%d\n",l,AHIBase->lib_Version,AHIBase->lib_Revision);if(l){write_log("%s neg %d pos %d ver %d cnt %d\n",l->lib_Node.ln_Name,l->lib_NegSize,l->lib_PosSize,l->lib_Version,l->lib_OpenCnt);for(i=6;i<=60;i+=6)write_log("%04x %08x\n",*(UWORD*)((char*)l-i),*(ULONG*)((char*)l-i+2));}}
  write_log("load %ld err %ld\n",AHI_LoadModeFile("DEVS:AudioModes/PAULA"),IoErr());write_log("load %ld err %ld\n",AHI_LoadModeFile("DEVS:AudioModes/FILESAVE"),IoErr());
  while((id=AHI_NextAudioID(id))!=AHI_INVALID_ID){char b[80]="";AHI_GetAudioAttrs(id,0,AHIDB_BufferLen,80,AHIDB_Name,(ULONG)b,TAG_DONE);write_log("%08lx %s\n",id,b);}
  CloseDevice((void*)q);AHIBase=0;return 0;}
 if(!init_sound()){write_log("init failed\n");return 0;}
 audio_save_options(lg,0);
 {frame_time_t next=uae_gethrtime();for(i=0;i<n;i++){
  if(c>3&&i==n/2)parse_mode(v[3]);
  while((long)(uae_gethrtime()-next)<0)WaitTOF();next+=efreq/50;vsyncmintime=next;
  for(k=0;k<882;k++){short s=sine[fr++%100];*sndbufpt++=s;*sndbufpt++=s/2;check_sound_buffers();}
  if(sound_poll_hook)sound_poll_hook();}}
 close_sound();write_log("end\n");CloseDevice((void*)&tr);return 0;}
