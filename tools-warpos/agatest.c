#include <exec/memory.h>
#include <graphics/gfxbase.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#define C ((volatile UWORD*)0xdff000)
#define R(o) C[(o)/2]
struct GfxBase*GfxBase;
static UWORD *cop,*cp; static UBYTE *pl; static UWORD *spr;
#define H 64
static void mv(UWORD r,UWORD v){*cp++=r;*cp++=v;}
static void wl(int y){ if(y>255){static int done;} *cp++=(y<<8)|1;*cp++=0xff00;}
static void pal(int bank,int i,ULONG rgb,UWORD c3){ /* cpu writes */ }
static ULONG col(int i){return ((ULONG)i<<16)|((ULONG)(255-i)<<8)|((i*7)&255);}
static void palette(UWORD c3){int i;for(i=0;i<256;i++){ULONG c=col(i);UWORD hi=((c>>12)&0xf00)|((c>>8)&0xf0)|((c>>4)&15),lo=((c>>8)&0xf00)|((c>>4)&0xf0)|(c&15);
 R(0x106)=c3|((i>>5)<<13);R(0x180+(i&31)*2)=hi;R(0x106)=c3|((i>>5)<<13)|0x200;R(0x180+(i&31)*2)=lo;}R(0x106)=c3;}
static int depth,bpr; static UWORD dbl;
static void put(int x,int y,int v){int p;UBYTE m=0x80>>(x&7);ULONG o=(ULONG)y*bpr+(x>>3);for(p=0;p<depth;p++){UBYTE*q=pl+(ULONG)p*H*bpr+o;if(v>>p&1)*q|=m;else*q&=~m;}}
static int f(int s,int x,int y){switch(s){
 case 2: { int k=(x/2+y)&3; return ((x*5+y*3)&0xfc)|k; } /* HAM8 */
 case 5: { int k=(x/2+y)&3; return (((x*5+y*3)&15)<<0)|(k<<4);} /* HAM6 */
 default:return (x+y*3)&((1<<depth)-1);}}
static void vb(int n){while(n--){while(!(((*(volatile ULONG*)0xdff004)&0x1ff00)==0x13000));while((((*(volatile ULONG*)0xdff004)&0x1ff00)==0x13000));}}
static void show(int s,int res,int d,int fm,UWORD con0,UWORD con1,UWORD con2,UWORD con3,UWORD con4,int spm){
 int w=320<<res,x,y,p; UWORD st=fm==0&&res?0x3c:0x38,sp; depth=d;bpr=w/8;
 int fw=fm==0?1:fm==3?4:2; int unit=(8*fw)>>res; if(unit==0)unit=1;
 sp= fw==1? (res?0xd4:0xd0) : 0x38+(w/(16*fw)-1)*unit;
 for(y=0;y<H;y++)for(x=0;x<w;x++)put(x,y,f(s,x,y));
 R(0x96)=0x01a0; palette(con3);
 cp=cop; mv(0x1fc,fm|(spm<<2)|dbl); mv(0x8e,0x2c81);mv(0x90,0x2cc1);mv(0x1e4,0x2100);mv(0x92,st);mv(0x94,sp);
 mv(0x100,0x0200);mv(0x102,con1);mv(0x104,con2);mv(0x106,con3);mv(0x10c,con4);mv(0x108,dbl==0x4000?-bpr:0);mv(0x10a,0);	/* BSCAN2: BPL1MOD on odd lines, BPL2MOD on even ones */
 for(p=0;p<8;p++){ULONG a=(ULONG)(spm>=0&&p<2&&s==7?spr+p*0x200:spr+0x800);mv(0x120+p*4,a>>16);mv(0x122+p*4,a);}
 for(p=0;p<d;p++){ULONG a=(ULONG)pl+(ULONG)p*H*bpr;mv(0xe0+p*4,a>>16);mv(0xe2+p*4,a);}
 wl(0x40);mv(0x100,con0|((d&7)<<12)|(d==8?0x10:0)|(res==1?0x8000:0)|(res==2?0x40:0)|0x201);
 wl(0x40+H);mv(0x100,0x201);*cp++=0xffff;*cp++=0xfffe;
 *(volatile ULONG*)0xdff080=(ULONG)cop;R(0x88)=0;R(0x96)=0x83a0; vb(90);
}
int main(void){int i;GfxBase=(void*)OpenLibrary("graphics.library",39);cop=AllocMem(4000,MEMF_CHIP|MEMF_CLEAR);pl=AllocMem(160L*H*8+64,MEMF_CHIP|MEMF_CLEAR);pl=(UBYTE*)(((ULONG)pl+63)&~63);
 spr=AllocMem(0x1400*2,MEMF_CHIP|MEMF_CLEAR);spr=(UWORD*)(((ULONG)spr+63)&~63);
 LoadView(0);WaitTOF();WaitTOF();Disable();R(0x9a)=0x7fff;
 show(0,0,8,0,0,0,0x24,0,0x11,0);
 show(1,1,8,3,0,0,0x24,0,0x11,0);
 show(2,0,8,3,0x800,0,0x24,0,0x11,0);
 show(3,2,8,3,0,0,0x24,0,0x11,0);
 show(4,0,8,3,0x400,0,0x24,0x1000,0x11,0);
 show(5,0,6,3,0x800,0,0x24,0,0x11,0);
 show(6,0,8,1,0,0,0x24,0,0xa511,0);
 /* sprites: 64 wide, hires, at x=0x81+40, y=0x44, 32 lines */
 for(i=0;i<2;i++){UWORD*q=spr+i*0x200;int y,k;int hx=0x81+40+i*80,vs=0x48+i*4,ve=vs+32;
  q[0]=(vs<<8)|(hx>>1);q[4]=(ve<<8)|(hx&1);q+=8;for(y=0;y<32;y++){for(k=0;k<4;k++){q[k]=0xaaaa^(y*0x1111);q[4+k]=0xcccc^(k<<8);}q+=8;}}
 show(7,0,8,3,0,0,0x24,0x80,0x00ef,3);
 show(8,0,8,3,0,0x0c34,0x24,0,0x11,0);
 show(9,1,4,0,0,0,0x24,0,0x11,0);
 show(7,1,8,3,0,0,0x24,0x80,0x00ef,3);
 show(7,0,8,3,0x800,0,0x24,0x80,0x00ef,3);
 show(7,0,8,3,0x400,0,0x24,0x1080,0x00ef,3);
 show(7,0,8,3,0,0,0x24,0x40,0x00ef,3);
 show(1,1,8,2,0,0,0x24,0,0x11,0);		/* FMODE 2 */
 dbl=0x4000; show(0,0,8,3,0,0,0x24,0,0x11,0);	/* bitplanes doubled */
 dbl=0x8000; spr[0]|=0x80; spr[0x200]|=0x80; spr[4]+=32<<8; spr[0x204]+=32<<8;
 show(7,0,8,3,0,0,0x24,0x80,0x00ef,3);		/* sprites doubled */
 dbl=0;
 for(;;)R(0x180)=0;
}
