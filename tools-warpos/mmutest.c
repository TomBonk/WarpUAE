#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
static BPTR out;static int cpu;static ULONG*root,*ptr,*pages;static int bad;
#define ok(n,c) do{int c_=(c);if(!c_)bad++;FPrintf(out,"%s: %s\n",n,c_?"ok":"BAD");}while(0)
struct F{ULONG d[4];UWORD sr;ULONG pc;UWORD fmt;UBYTE rest[84];} __attribute__((packed));
volatile int faults,mode;volatile ULONG faddr,fssw,fpc,wbd,wba;ULONG oldvec,vbr;ULONG*fixdesc;ULONG fixval;
extern void stub(void);
void handler(struct F*f)__asm("_handler");
static void flush(void){if(cpu==30)__asm volatile(".word 0xf000,0x2400");else __asm volatile(".word 0xf518");}
void handler(struct F*f){faults++;fpc=f->pc;
 if(cpu==40){faddr=*(ULONG*)(f->rest+0x14-8);fssw=*(UWORD*)(f->rest+4);wbd=*(ULONG*)(f->rest+0x1c-8);wba=*(ULONG*)(f->rest+0x18-8);}
 else if(cpu==60){faddr=*(ULONG*)f->rest;fssw=*(ULONG*)(f->rest+4);}
 else{faddr=*(ULONG*)(f->rest+8);fssw=*(UWORD*)(f->rest+2);wbd=*(ULONG*)(f->rest+0x10);}
 if(mode==1){*fixdesc=fixval;flush();}
 if(mode==2&&cpu==30){*(UWORD*)(f->rest+2)&=~0x100;*(ULONG*)(f->rest+0x24)=0x55aa1234;}
 if(faults>20)*fixdesc=fixval,flush();
}
__asm(".text\n.even\n.globl _stub\n_stub: movem.l d0-d1/a0-a1,-(sp)\n move.l sp,-(sp)\n jsr _handler\n addq.l #4,sp\n movem.l (sp)+,d0-d1/a0-a1\n rte\n");
static ULONG tt[4],rp[2],tc,zero,msr;static UWORD msr30;static ULONG ptaddr;
static ULONG sv(ULONG(*f)(void)){register ULONG d0 __asm("d0");register void*a5 __asm("a5")=f;register struct ExecBase*a6 __asm("a6")=SysBase;__asm volatile("jsr a6@(-30:w)":"=d"(d0):"a"(a5),"a"(a6):"d1","a0","a1","cc","memory");return d0;}
#define SUPER(name,body) ULONG name(void);__asm(".text\n.even\n_" #name ": " body "\n rte\n");
SUPER(getvbr,"movec vbr,d0")
SUPER(on40,"movec dtt0,d0\n move.l d0,_tt\n movec dtt1,d0\n move.l d0,_tt+4\n movec itt0,d0\n move.l d0,_tt+8\n movec itt1,d0\n move.l d0,_tt+12\n moveq #0,d0\n movec d0,dtt0\n movec d0,dtt1\n movec d0,itt0\n movec d0,itt1\n move.l _root0,d0\n movec d0,srp\n movec d0,urp\n .word 0xf518\n move.l #0x8000,d0\n movec d0,tc")
SUPER(off40,"move.l _tt,d0\n movec d0,dtt0\n move.l _tt+4,d0\n movec d0,dtt1\n move.l _tt+8,d0\n movec d0,itt0\n move.l _tt+12,d0\n movec d0,itt1\n moveq #0,d0\n movec d0,tc\n .word 0xf518")
SUPER(on30,"lea _rp,a0\n .word 0xf010,0x4c00\n .word 0xf000,0x2400\n lea _tc,a0\n .word 0xf010,0x4000")
SUPER(off30,"lea _zero,a0\n .word 0xf010,0x4000")
SUPER(flush40,".word 0xf518")
SUPER(flush30,".word 0xf000,0x2400")
SUPER(pt40,"moveq #5,d0\n movec d0,dfc\n move.l _ptaddr,a0\n .word 0xf568\n movec mmusr,d0")
SUPER(pt30,"move.l _ptaddr,a0\n .word 0xf010,0x9e15\n lea _msr30,a0\n .word 0xf010,0x6200\n moveq #0,d0\n move.w _msr30,d0")
SUPER(plpa,"moveq #5,d0\n movec d0,dfc\n move.l _ptaddr,a0\n .word 0xf5c8\n move.l a0,d0")
extern ULONG root0;ULONG root0;
#define ON() sv(cpu==30?on30:on40)
#define OFF() sv(cpu==30?off30:off40)
#define FL() sv(cpu==30?flush30:flush40)
#define D(a) pages[(ULONG)(a)>>12]
int main(void){int i;UBYTE*mem=AllocMem(300000,MEMF_CLEAR|MEMF_PUBLIC);volatile UBYTE*A,*B,*C;ULONG v;
 out=Open("SYS:t/mmu.log",MODE_NEWFILE);
 cpu=(*(UBYTE*)0x297&0x80)?60:(SysBase->AttnFlags&8)?40:30;
 {char arg[8];int n=GetVar("CPU",arg,8,0);if(n>0)cpu=(arg[0]-'0')*10;}
 FPrintf(out,"cpu 680%ld attn %04lx\n",cpu,SysBase->AttnFlags);
 mem=(UBYTE*)(((ULONG)mem+4095)&~4095);root=(void*)mem;ptr=(void*)(mem+512);pages=(void*)(mem+4096);
 A=mem+4096+32768;B=A+4096;C=B+8192;
 for(i=0;i<128;i++){root[i]=0;ptr[i]=((ULONG)(pages+64*i))|2;}
 root[0]=(ULONG)ptr|2;for(i=0;i<8192;i++)pages[i]=i<<12|1;
 if(cpu==30)root[0x7f]=0;
 root0=(ULONG)root;rp[0]=0x7fff0002;rp[1]=root0;tc=0x80c07760;
 vbr=sv(getvbr);oldvec=*(ULONG*)(vbr+8);
 *(ULONG*)A=0x11111111;*(ULONG*)B=0x22222222;
 Forbid();ON();v=*(ULONG*)A;Permit();ok("identity",v==0x11111111);
 Delay(10);{BPTR f=Open("SYS:t/mmu2.txt",MODE_NEWFILE);Write(f,(void*)A,4);Close(f);f=Open("SYS:t/mmu2.txt",MODE_OLDFILE);v=0;Read(f,&v,4);Close(f);ok("files with the MMU on",v==0x11111111);}
 D(A)=(ULONG)B|1;FL();v=*(ULONG*)A;ok("other page",v==0x22222222);*(volatile ULONG*)(A+8)=0x33333333;
 i=D(A)&0x18;D(A)=(ULONG)A|1;FL();ok("write to it",*(volatile ULONG*)(B+8)==0x33333333&&*(volatile ULONG*)(A+8)==0);
 ok("used and modified bits",i==0x18&&(D(A)&0x18)==0x08);
 *(volatile ULONG*)(A+4094)=0x12345678;ok("long over two pages",*(volatile UWORD*)(A+4094)==0x1234&&*(volatile UWORD*)B==0x5678&&*(volatile ULONG*)(A+4094)==0x12345678);
 *(volatile ULONG*)(A+4093)=0xabcdef01;ok("odd long over two pages",*(volatile ULONG*)(A+4093)==0xabcdef01&&*(volatile UBYTE*)(A+4095)==0xef&&*(volatile UBYTE*)B==0x01);
 *(ULONG*)A=0x11111111;
 Forbid();*(ULONG*)(vbr+8)=(ULONG)stub;
 mode=1;faults=0;fixdesc=&D(A);fixval=(ULONG)A|1;D(A)=0;FL();{register ULONG x __asm("d2")=5;register volatile UBYTE*p __asm("a2")=A;__asm volatile("add.l (%1)+,%0":"+d"(x),"+a"(p));ok("read fault, page comes",x==0x11111116&&p==A+4&&faults==1&&faddr==(ULONG)A);}
 faults=0;D(A)=0;FL();*(volatile UWORD*)(A+6)=0x7777;ok("write fault, page comes",faults==1&&faddr==(ULONG)A+6);FPrintf(out,"  ssw %08lx data %08lx, memory %04lx\n",fssw,wbd,*(volatile UWORD*)(A+6));
 faults=0;D(A)=0;FL();{register volatile ULONG*p __asm("a2")=(void*)(A+12);ULONG r0,r1;__asm volatile("movem.l (%2),d2-d5\n move.l d2,%0\n move.l d5,%1":"=m"(r0),"=m"(r1):"a"(p):"d2","d3","d4","d5");ok("movem read",faults==1&&faddr==(ULONG)A+12);}
 mode=2;*(volatile ULONG*)(C)=0x99999999;faults=0;fixdesc=&D(C);fixval=(ULONG)C|1;
 if(cpu!=60){D(C)=(ULONG)C|5;FL();*(volatile ULONG*)C=0x44444444;v=*(volatile ULONG*)C;ok("write protected, access dropped",faults==1&&v==0x99999999&&faddr==(ULONG)C&&wbd==0x44444444);FPrintf(out,"  faults %ld value %08lx data %08lx\n",faults,v,wbd);}
 if(cpu==30){faults=0;D(C)=0;FL();v=*(volatile ULONG*)C;ok("read, data from the handler",faults==1&&v==0x55aa1234);}
 if(cpu==60){mode=1;D(C)=(ULONG)C|5;FL();*(volatile ULONG*)C=0x44444444;v=*(volatile ULONG*)C;ok("write protected, then allowed",faults==1&&v==0x44444444);}
 D(C)=(ULONG)C|1;FL();
 *(ULONG*)(vbr+8)=oldvec;Permit();
 D(A)=(ULONG)B|1|(cpu==30?0:0x40)|4;FL();ptaddr=(ULONG)A+0x123;
 if(cpu==40){v=sv(pt40);ok("ptest",(v&~0x18)==((ULONG)B|0x45));FPrintf(out,"  mmusr %08lx\n",v);}
 if(cpu==30){v=sv(pt30);ok("ptest",(v&0x807)==0x803);FPrintf(out,"  mmusr %04lx\n",v);}
 if(cpu==60){v=sv(plpa);ok("plpar",v==(ULONG)B+0x123);}
 D(A)=(ULONG)A|1;FL();
 {struct DateStamp a,b;volatile ULONG k=0;DateStamp(&a);for(i=0;i<300000;i++)k+=i;DateStamp(&b);FPrintf(out,"300000 loops with MMU: %ld ticks\n",(b.ds_Minute-a.ds_Minute)*3000+b.ds_Tick-a.ds_Tick);}
{char arg[8];if(GetVar("HOLD",arg,8,0)>0){D(A)=(ULONG)B|1;FL();for(i=0;i<12;i++){Delay(50);*(volatile ULONG*)B=i;FPrintf(out,"tick %ld remapped %ld\n",i,*(volatile ULONG*)A==i);}}} OFF();FPrintf(out,"ttr were %08lx %08lx %08lx %08lx\n",tt[0],tt[1],tt[2],tt[3]);ok("off",*(volatile ULONG*)A==*(ULONG*)A);
 {struct DateStamp a,b;volatile ULONG k=0;DateStamp(&a);for(i=0;i<300000;i++)k+=i;DateStamp(&b);FPrintf(out,"300000 loops without: %ld ticks\n",(b.ds_Minute-a.ds_Minute)*3000+b.ds_Tick-a.ds_Tick);}
 FPrintf(out,"END, %ld bad\n",bad);Close(out);return 0;}
