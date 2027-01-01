/* Runs from the test disc, reports through the serial port */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <devices/cd.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static void rput(char c){register struct ExecBase*b __asm("a6")=SysBase;register char d __asm("d0")=c;__asm volatile("jsr a6@(-516:w)":"+d"(d):"a"(b):"d1","a0","a1","cc","memory");}
static void say(const char*f,...){char b[300],*p=b;va_list a;va_start(a,f);vsprintf(b,f,a);va_end(a);while(*p)rput(*p++);}
#define AK ((volatile UBYTE*)0xb80000)
/* I2C */
static void dl(void){volatile UBYTE*c=(UBYTE*)0xbfe001;int i;for(i=0;i<3;i++)(void)*c;}
static void bus(int scl,int sda){AK[0x32]=0xc0;AK[0x30]=(scl?0x80:0)|(sda?0x40:0);dl();}
static void start(void){bus(1,1);bus(1,0);bus(0,0);}
static void stop(void){bus(0,0);bus(1,0);bus(1,1);}
static int rd(void){int v;AK[0x32]=0x80;AK[0x30]=0;dl();AK[0x30]=0x80;dl();v=AK[0x30]>>6&1;AK[0x30]=0;dl();return v;}
static int wr(int v){int i;for(i=7;i>=0;i--){bus(0,v>>i&1);bus(1,v>>i&1);bus(0,v>>i&1);}return rd();}
static int rb(int ack){int i,v=0;for(i=0;i<8;i++)v=v*2+rd();bus(0,!ack);bus(1,!ack);bus(0,!ack);return v;}
static void nv(void){
 int i,n,e=0,a;
 for(a=0x120;a<0x140;a+=16){start();e+=wr(0xa0|(a>>7&6));e+=wr(a&255);for(i=0;i<16;i++)e+=wr((a+i)*7&255);stop();}
 say("nvram write, missing acks %ld\n",e);
 start();wr(0xa0|(0x120>>7&6));wr(0x20);start();n=wr(0xa1|(0x120>>7&6));
 for(e=i=0;i<32;i++)if(rb(i<31)!=((0x120+i)*7&255))e++;
 stop();say("nvram read, ack %ld, errors %ld\n",n,e);}
static void c2p(void){
 static UBYTE px[32];ULONG r[8];int i,j,e=0;volatile ULONG*c=(ULONG*)0xb80038;
 for(i=0;i<32;i++)px[i]=i*37+11;
 for(i=0;i<8;i++)*c=((ULONG*)px)[i];
 for(i=0;i<8;i++)r[i]=*c;
 for(i=0;i<8;i++)for(j=0;j<32;j++)if((r[i]>>(31-j)&1)!=(px[j]>>i&1))e++;
 say("c2p id %08lx errors %ld\n",*(volatile ULONG*)0xb80000,e);}
static int pad(void){volatile UWORD*pg=(UWORD*)0xdff034,*pr=(UWORD*)0xdff016;volatile UBYTE*pra=(UBYTE*)0xbfe001,*dd=(UBYTE*)0xbfe201;int i,v=0;
 Disable();*dd|=0x80;*pra&=0x7f;*pg=0x6f00;for(i=0;i<8;i++)(void)*pra;
 for(i=0;i<8;i++){int k;for(k=0;k<6;k++)(void)*pra;v=v*2+!(*pr&0x4000);*pra|=0x80;*pra&=0x7f;}
 *dd&=0x7f;*pg=0xff00;Enable();return v;}
int main(void){
 struct MsgPort*mp=CreateMsgPort();struct IOStdReq*io=(void*)CreateIORequest(mp,sizeof*io);struct CDInfo inf;static union CDTOC toc[20];static struct QCode q;int i,e;
 say("\nTEST START\n");{BPTR f=Open("SYS:TICK",MODE_OLDFILE);if(f){Close(f);for(i=0;i<40;i++){Delay(50);if(i<30){int p=pad(),r=!(*(UBYTE*)0xbfe001&0x80);say("pad %02lx fire %ld joy %04lx\n",p,r,*(UWORD*)0xdff00c);}say("tick %ld cia b %02lx%02lx%02lx a %02lx%02lx%02lx\n",i,*(UBYTE*)0xbfda00,*(UBYTE*)0xbfd900,*(UBYTE*)0xbfd800,*(UBYTE*)0xbfea01,*(UBYTE*)0xbfe901,*(UBYTE*)0xbfe801);}return 0;}}
 nv();c2p();
 e=OpenDevice("cd.device",0,(void*)io,0);say("open cd.device: %ld\n",e);if(e)return 0;
 io->io_Command=CD_INFO;io->io_Data=&inf;io->io_Length=sizeof inf;e=DoIO((void*)io);
 say("info %ld: status %04lx sector %ld speed %ld audio %ld\n",e,inf.Status,inf.SectorSize,inf.ReadSpeed,inf.AudioPrecision);
 io->io_Command=CD_TOCLSN;io->io_Data=toc;io->io_Offset=0;io->io_Length=20;e=DoIO((void*)io);
 say("toc %ld: tracks %ld-%ld leadout %ld\n",e,toc[0].Summary.FirstTrack,toc[0].Summary.LastTrack,toc[0].Summary.LeadOut.LSN);
 for(i=1;i<=toc[0].Summary.LastTrack;i++)say("  track %ld ctl %02lx at %ld\n",toc[i].Entry.Track,toc[i].Entry.CtlAdr,toc[i].Entry.Position.LSN);
 {ULONG*b=AllocMem(65536,MEMF_FAST|MEMF_PUBLIC),n=0,l,k;BPTR f=Open("CD0:PATTERN.DAT",MODE_OLDFILE);if(!f)f=Open("SYS:PATTERN.DAT",MODE_OLDFILE);e=0;
  struct DateStamp a,z;DateStamp(&a);
  if(f){while((l=Read(f,b,65536))>0)for(k=0;k<l/4;k++,n++)if(b[k]!=n*2654435761UL)e++;Close(f);}
  DateStamp(&z);
  say("pattern: %ld longs, %ld errors, %ld ticks\n",n,e,(z.ds_Minute-a.ds_Minute)*3000+z.ds_Tick-a.ds_Tick);}
 io->io_Command=CD_PLAYTRACK;io->io_Data=0;io->io_Offset=2;io->io_Length=1;SendIO((void*)io);
 {struct IOStdReq*io2=(void*)CreateIORequest(mp,sizeof*io);*io2=*io;io2->io_Message.mn_ReplyPort=mp;
 struct MsgPort*m2=CreateMsgPort();io2->io_Message.mn_ReplyPort=m2;
 for(i=0;i<7;i++){Delay(50);io2->io_Command=i&1?CD_QCODELSN:CD_QCODEMSF;io2->io_Data=&q;io2->io_Length=0;e=DoIO((void*)io2);
  say("  q %ld: err %ld track %ld idx %ld at %ld disk %ld; play done %ld\n",i,e,q.Track,q.Index,q.TrackPosition.LSN,q.DiskPosition.LSN,CheckIO((void*)io)?1:0);}
 }
 say("play: %ld\n",WaitIO((void*)io));
 say("TEST END\n");return 0;}
