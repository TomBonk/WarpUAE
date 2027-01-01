#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <exec/memory.h>
#include <hardware/custom.h>
#include <hardware/intbits.h>
#include <exec/interrupts.h>
volatile struct Custom *c=(void*)0xdff000;
static void w(int n){__asm volatile("1: dbf %0,1b":"+d"(n)::"cc");}
static void lines(int n){while(n--){UBYTE v=*(volatile UBYTE*)0xdff006;while(v==*(volatile UBYTE*)0xdff006);}}
static BYTE*s[4],*z;static int L=8000,mode,tick,row;static int hw[4]={32,16,9,5};
/* one row = 6 vblanks; each row triggers all four channels; volume 64 */
static void play(void){int i;if(tick++%8)return;if(row++>=30)return;
 if(mode<2){c->dmacon=0xf;for(i=0;i<4;i++){c->aud[i].ac_ptr=(UWORD*)s[i];c->aud[i].ac_len=L/2;c->aud[i].ac_per=300;c->aud[i].ac_vol=48;}if(mode)lines(7);else w(500);c->dmacon=0x800f;if(mode)lines(7);else w(500);for(i=0;i<4;i++){c->aud[i].ac_ptr=(UWORD*)z;c->aud[i].ac_len=1;}}
 else for(i=0;i<4;i++){c->dmacon=1<<i;w(mode==2?500:60);c->aud[i].ac_ptr=(UWORD*)s[i];c->aud[i].ac_len=L/2;c->aud[i].ac_per=300;c->aud[i].ac_vol=48;c->dmacon=0x8000|(1<<i);w(mode==2?500:60);c->aud[i].ac_ptr=(UWORD*)z;c->aud[i].ac_len=1;}}
static ULONG isr(void){play();return 0;}
static int vp(void){ULONG v;v=*(volatile ULONG*)0xdff004;return(v>>8)&0x1ff;}
int main(int ac,char**av){int i,k;static struct Interrupt in;z=AllocMem(4,MEMF_CHIP|MEMF_CLEAR);
for(k=0;k<4;k++){s[k]=AllocMem(L,MEMF_CHIP);for(i=0;i<L;i++){int a=100*(L-i)/L;s[k][i]=((i/hw[k])&1)?a:-a;}}
if(ac>1&&av[1][0]=='L'){int m;for(m=0;m<4;m++){mode=m==1?2:m==0?0:m==2?1:3;row=tick=0;Disable();for(i=0;i<240;i++){while(vp()!=311);play();while(vp()>300);}Enable();c->dmacon=0xf;Delay(50);}return 0;}
for(mode=0;mode<4;mode++){row=tick=0;if(ac>1){for(i=0;i<30*8;i++){WaitTOF();play();}}else{in.is_Node.ln_Type=NT_INTERRUPT;in.is_Node.ln_Pri=-60;in.is_Code=(void*)isr;AddIntServer(INTB_VERTB,&in);Delay(245);RemIntServer(INTB_VERTB,&in);}c->dmacon=0xf;Delay(50);}
return 0;}
