#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <string.h>
#include <stdlib.h>
static BPTR lg; static int bad,n; static char dir[100];
static ULONG sd=1; static ULONG rn(void){sd^=sd<<13;sd^=sd>>17;sd^=sd<<5;return sd>>1;}
#define T(c) do{n++;if(!(c)){bad++;FPrintf(lg,"FAIL line %ld: " #c " (IoErr %ld)\n",__LINE__,IoErr());Flush(lg);}}while(0)
static char*P(const char*f){static char b[4][200];static int i;i=(i+1)&3;strcpy(b[i],dir);AddPart(b[i],(char*)f,200);return b[i];}
#define MX 150000
static UBYTE *m,*tmp;
static void rnd(int hs){ /* random access against a model */
 int size=0,i,h,pos[2]={0,0};BPTR f[2];
 f[0]=Open(P("rand"),MODE_NEWFILE);T(f[0]);Close(f[0]);f[0]=Open(P("rand"),MODE_OLDFILE);f[1]=hs>1?Open(P("RAND"),MODE_OLDFILE):0;T(f[0]);if(hs>1)T(f[1]);
 for(i=0;i<700;i++){int op=rn()%10,l=rn()%8?rn()%700:rn()%40000;h=hs>1?rn()%2:0;
  if(op<4){int r;int e=size-pos[h];if(e<0)e=0;if(e>l)e=l;r=Read(f[h],tmp,l);if(r!=e||memcmp(tmp,m+pos[h],e)){bad++;FPrintf(lg,"FAIL rand read i=%ld h=%ld pos=%ld len=%ld got %ld exp %ld\n",i,h,pos[h],l,r,e);break;}pos[h]+=e;}
  else if(op<8){int k;if(pos[h]+l>MX)l=MX-pos[h];for(k=0;k<l;k++)tmp[k]=rn();k=Write(f[h],tmp,l);if(k!=l){bad++;FPrintf(lg,"FAIL write %ld %ld err %ld\n",k,l,IoErr());break;}CopyMem(tmp,m+pos[h],l);pos[h]+=l;if(pos[h]>size)size=pos[h];}
  else if(op==8){int p=size?rn()%(size+1):0;int w=rn()%3,r;r=w==0?Seek(f[h],p,OFFSET_BEGINNING):w==1?Seek(f[h],p-size,OFFSET_END):Seek(f[h],p-pos[h],OFFSET_CURRENT);if(r!=pos[h]){bad++;FPrintf(lg,"FAIL seek i=%ld got %ld exp %ld\n",i,r,pos[h]);break;}pos[h]=p;}
  else if(hs==1&&rn()%4==0){int ns=rn()%(size+2000>MX?MX:size+2000),r;r=SetFileSize(f[h],ns,OFFSET_BEGINNING);if(r!=ns){bad++;FPrintf(lg,"FAIL setsize i=%ld got %ld exp %ld err %ld\n",i,r,ns,IoErr());break;}
    if(ns>size){Seek(f[h],size,OFFSET_BEGINNING);Read(f[h],m+size,ns-size);}size=ns;pos[h]=0;Seek(f[h],0,OFFSET_BEGINNING);}
 }
 n++;Close(f[0]);if(f[1])Close(f[1]);
 {struct FileInfoBlock*fib=AllocDosObject(DOS_FIB,0);BPTR l=Lock(P("rand"),SHARED_LOCK);T(l);T(Examine(l,fib));T(fib->fib_Size==size);UnLock(l);FreeDosObject(DOS_FIB,fib);}
 f[0]=Open(P("rand"),MODE_OLDFILE);i=Read(f[0],tmp,MX);T(i==size&&!memcmp(tmp,m,size));Close(f[0]);
}
int main(int c,char**v){struct FileInfoBlock*fib;BPTR f,l,o;struct DateStamp d={5000,600,250};int i,k;char*s;
 lg=Open("DH0:t/fstest.txt",MODE_READWRITE);Seek(lg,0,OFFSET_END);strcpy(dir,v[1]);m=AllocVec(MX+100000,MEMF_CLEAR);tmp=AllocVec(MX+100000,0);fib=AllocDosObject(DOS_FIB,0);
 ((struct Process*)FindTask(0))->pr_WindowPtr=(APTR)-1;
 FPrintf(lg,"--- %s\n",dir);
 if(c>2&&v[2][0]=='v'){ /* verify after reboot */
  f=Open(P("keep"),MODE_OLDFILE);T(f);if(f){i=Read(f,tmp,MX);T(i==100000);sd=77;for(k=0;k<i;k++)if(tmp[k]!=(UBYTE)rn())break;T(k==100000);Close(f);}
  l=Lock(P("Sub/new name"),SHARED_LOCK);T(l);if(l){T(Examine(l,fib));T(!strcmp(fib->fib_FileName,"new name"));T(!strcmp(fib->fib_Comment,"A comment"));T(fib->fib_Protection==0x25);T(fib->fib_Date.ds_Days==5000&&fib->fib_Date.ds_Minute==600);UnLock(l);}
  FPrintf(lg,"verify: %ld tests, %ld bad\n",n,bad);Close(lg);return 0;}
 if(c>2&&v[2][0]=='f'){char vn[40];strcpy(vn,dir);T(Inhibit(vn,DOSTRUE));T(Format(vn,"Test",0x444f5301));T(Inhibit(vn,DOSFALSE));Delay(50);}
 l=CreateDir(P("Sub"));T(l);if(l)UnLock(l);l=CreateDir(P("sub"));T(!l&&IoErr()==ERROR_OBJECT_EXISTS);if(l)UnLock(l);
 f=Open(P("Sub/File1"),MODE_NEWFILE);T(f);T(Write(f,"hello",5)==5);
 l=Lock(P("Sub/File1"),SHARED_LOCK);T(!l);if(l)UnLock(l);
 T(ExamineFH(f,fib));T(fib->fib_Size==5);T(Close(f));
 f=Open(P("sub/FILE1"),MODE_READWRITE);T(f);T(Seek(f,0,OFFSET_END)==0);T(Write(f," world",6)==6);T(Close(f));
 f=Open(P("Sub/File1"),MODE_OLDFILE);T(Read(f,tmp,100)==11&&!memcmp(tmp,"hello world",11));T(Read(f,tmp,100)==0);T(Seek(f,12,OFFSET_BEGINNING)==-1);T(Seek(f,-11,OFFSET_END)==11);T(Seek(f,0,OFFSET_CURRENT)==0);Close(f);
 T(!Open(P("Sub/none"),MODE_OLDFILE)&&IoErr()==ERROR_OBJECT_NOT_FOUND);T(!Open(P("nodir/none"),MODE_NEWFILE)&&(IoErr()==205||IoErr()==204));
 T(Rename(P("Sub/File1"),P("Sub/new name")));T(!Lock(P("Sub/File1"),SHARED_LOCK));
 T(SetProtection(P("Sub/new name"),0x25));T(SetComment(P("Sub/new name"),"A comment"));T(SetFileDate(P("Sub/new name"),&d));
 T(!DeleteFile(P("Sub/new name"))&&IoErr()==ERROR_DELETE_PROTECTED);T(!DeleteFile(P("Sub"))&&IoErr()==ERROR_DIRECTORY_NOT_EMPTY);
 l=Lock(P("Sub/NEW NAME"),SHARED_LOCK);T(l);T(Examine(l,fib));T(!strcmp(fib->fib_FileName,"new name"));T(!strcmp(fib->fib_Comment,"A comment"));T(fib->fib_Protection==0x25);T(fib->fib_DirEntryType<0&&fib->fib_Size==11);T(fib->fib_Date.ds_Days==5000&&fib->fib_Date.ds_Minute==600&&fib->fib_Date.ds_Tick==250);UnLock(l);
 for(i=0;i<60;i++){char nm[60];strcpy(nm,"Sub/many");nm[8]='a'+i/10;nm[9]='0'+i%10;nm[10]=0;f=Open(P(nm),MODE_NEWFILE);if(!f)break;Write(f,nm,i);Close(f);}T(i==60);
 l=Lock(P("Sub"),SHARED_LOCK);T(Examine(l,fib));T(fib->fib_DirEntryType>0);for(i=0,k=0;ExNext(l,fib);i++)k+=fib->fib_Size;T(IoErr()==ERROR_NO_MORE_ENTRIES);T(i==61&&k==59*30+11);
 o=CurrentDir(l);f=Open("manya5",MODE_OLDFILE);T(f);T(NameFromFH(f,tmp,200));T(!stricmp(FilePart(tmp),"manya5"));if(f)Close(f);{BPTR p=ParentDir(l);T(p);UnLock(p);}CurrentDir(o);UnLock(l);
 for(i=0;i<60;i++){char nm[60];strcpy(nm,"Sub/many");nm[8]='a'+i/10;nm[9]='0'+i%10;nm[10]=0;if(!DeleteFile(P(nm)))break;}T(i==60);
 l=CreateDir(P("Sub/Deep"));if(l)UnLock(l);T(Rename(P("Sub/Deep"),P("Deeper")));f=Open(P("Deeper/x"),MODE_NEWFILE);T(f);Close(f);T(Rename(P("Deeper"),P("deeper")));l=Lock(P("DEEPER"),SHARED_LOCK);T(l);Examine(l,fib);T(!strcmp(fib->fib_FileName,"deeper"));UnLock(l);l=Lock(P("deeper/x"),SHARED_LOCK);T(l);UnLock(l);T(DeleteFile(P("deeper/x")));T(DeleteFile(P("deeper")));
 FPrintf(lg,"r1\n");Flush(lg);rnd(1);FPrintf(lg,"r2\n");Flush(lg);rnd(2);FPrintf(lg,"r3\n");Flush(lg);T(DeleteFile(P("rand")));
 {struct NotifyRequest *nr=AllocVec(sizeof*nr,MEMF_CLEAR);BYTE sg=AllocSignal(-1);nr->nr_Name=P("notify");nr->nr_Flags=NRF_SEND_SIGNAL;nr->nr_stuff.nr_Signal.nr_Task=FindTask(0);nr->nr_stuff.nr_Signal.nr_SignalNum=sg;T(StartNotify(nr));f=Open(P("notify"),MODE_NEWFILE);Write(f,"x",1);Close(f);Delay(25);T(SetSignal(0,1L<<sg)&(1L<<sg));EndNotify(nr);DeleteFile(P("notify"));}
 {static struct InfoData id __attribute__((aligned(4)));l=Lock(dir,SHARED_LOCK);T(l);T(Info(l,&id));T(id.id_NumBlocks>1000&&id.id_BytesPerBlock>=512);UnLock(l);}
 f=Open(P("keep"),MODE_NEWFILE);sd=77;for(i=0;i<100000;i++)tmp[i]=rn();for(i=0;i<100000;i+=k){k=100000-i<777?100000-i:777;Write(f,tmp+i,k);}T(Close(f));
 FPrintf(lg,"%ld tests, %ld bad\n",n,bad);Close(lg);return 0;}
