#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <time.h>
#include <utime.h>
#include <sys/stat.h>
#include <dos/dos.h>
int fd_calls,fd_n[20]; static const char*const fn[]={"Lock","Examine","ExAll","Open","Close","Read","Write","Seek","other"};
static LONG err; LONG IoErr(void){return err;}
#define CALL(k) (fd_calls++,fd_n[k]++)
static void rep(void){int i;fprintf(stderr,"DOSCALLS %d:",fd_calls);for(i=0;i<9;i++)fprintf(stderr," %s=%d",fn[i],fd_n[i]);fprintf(stderr,"\n");}
static void ini(void){static int d;if(!d){d=1;atexit(rep);}}
struct h{char*p;int fd,excl,islock,pos;int exidx;};
static struct h*op[500];
struct at{char*p;LONG prot;char com[80];struct at*n;}*ats;
static struct at*at(const char*p,int mk){struct at*a;for(a=ats;a;a=a->n)if(!strcmp(a->p,p))return a;if(!mk)return 0;a=calloc(1,sizeof*a);a->p=strdup(p);a->n=ats;ats=a;return a;}
static int seterr(void){err=errno==ENOENT?205:errno==EEXIST?203:errno==ENOTEMPTY?216:errno==EACCES?223:errno==ENOSPC?221:errno==EISDIR?212:errno==ENOTDIR?212:999;return 0;}
/* case insensitive resolve; last component may be missing if mk */
static char*res(const char*in,int mk){static char o[4096];char tmp[4096],*c,*s;struct stat st;int l;ini();strcpy(tmp,in);l=strlen(tmp);while(l>1&&tmp[l-1]=='/')tmp[--l]=0;strcpy(o,tmp[0]=='/'?"":".");
 for(c=strtok_r(tmp,"/",&s);c;){char*nx=strtok_r(0,"/",&s);int ol=strlen(o);strcat(o,"/");strcat(o,c);if(lstat(o,&st)){DIR*d;struct dirent*e;int ok=0;o[ol]=0;d=opendir(ol?o:"/");if(d){while((e=readdir(d)))if(!strcasecmp(e->d_name,c)){strcat(o,"/");strcat(o,e->d_name);ok=1;break;}closedir(d);}
   if(!ok){if(mk&&!nx){strcat(o,"/");strcat(o,c);return o;}err=nx?204:205;if(nx)err=205;return 0;}}c=nx;}return o;}
static struct h*newh(const char*p){struct h*h=calloc(1,sizeof*h);int i;h->p=strdup(p);h->fd=-1;for(i=0;op[i];i++);op[i]=h;return h;}
static void delh(struct h*h){int i;for(i=0;i<500;i++)if(op[i]==h)op[i]=0;free(h->p);free(h);}
static int busy(const char*p,int any){int i;for(i=0;i<500;i++)if(op[i]&&(any||op[i]->excl)&&!strcmp(op[i]->p,p)){err=202;return 1;}return 0;}
BPTR Lock(STRPTR n,LONG m){char*p=res(n,0);CALL(0);if(!p||busy(p,0))return 0;{struct h*h=newh(p);h->islock=1;return(BPTR)h;}}
void UnLock(BPTR l){CALL(8);if(l)delh((void*)l);}
static void ds(time_t t,LONG*d,LONG*m,LONG*k){t-=(8*365+2)*86400;*d=t/86400;*m=t%86400/60;*k=t%60*50;}
static int fill(const char*p,struct FileInfoBlock*f){struct stat s;struct at*a;char*b;if(stat(p,&s))return seterr();b=strrchr(p,'/');memset(f,0,sizeof*f);strncpy(f->fib_FileName,b?b+1:p,107);f->fib_DirEntryType=f->fib_EntryType=S_ISDIR(s.st_mode)?2:-3;f->fib_Size=S_ISDIR(s.st_mode)?0:s.st_size;f->fib_NumBlocks=(s.st_size+511)/512;ds(s.st_mtime,&f->fib_Date.ds_Days,&f->fib_Date.ds_Minute,&f->fib_Date.ds_Tick);if((a=at(p,0))){f->fib_Protection=a->prot;strcpy(f->fib_Comment,a->com);}return-1;}
LONG Examine(BPTR l,struct FileInfoBlock*f){CALL(1);return fill(((struct h*)l)->p,f);}
LONG ExamineFH(BPTR l,struct FileInfoBlock*f){CALL(1);return fill(((struct h*)l)->p,f);}
LONG ExAll(BPTR l,struct ExAllData*b,LONG sz,LONG t,struct ExAllControl*c){struct h*h=(void*)l;DIR*d=opendir(h->p);struct dirent*e;int i=0;struct ExAllData*prev=0;char*q=(char*)b,*end=q+(sz>2000?2000:sz);CALL(2);c->eac_Entries=0;if(!d){seterr();return 0;}
 while((e=readdir(d))){char full[4096];struct FileInfoBlock f;struct ExAllData*x;if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;if(i++<(int)c->eac_LastKey)continue;sprintf(full,"%s/%s",h->p,e->d_name);if(!fill(full,&f)){c->eac_LastKey++;continue;}
  if(q+sizeof*x+200>end){closedir(d);return-1;}x=(void*)q;q+=sizeof*x;x->ed_Next=0;x->ed_Name=(void*)q;strcpy(q,f.fib_FileName);q+=strlen(q)+1;x->ed_Comment=(void*)q;strcpy(q,f.fib_Comment);q+=strlen(q)+1;q=(char*)(((long)q+3)&~3);x->ed_Type=f.fib_DirEntryType;x->ed_Size=f.fib_Size;x->ed_Prot=f.fib_Protection;x->ed_Days=f.fib_Date.ds_Days;x->ed_Mins=f.fib_Date.ds_Minute;x->ed_Ticks=f.fib_Date.ds_Tick;if(prev)prev->ed_Next=x;prev=x;c->eac_Entries++;c->eac_LastKey++;}
 closedir(d);err=232;return 0;}
BPTR Open(STRPTR n,LONG m){int nw=m==MODE_NEWFILE;char*p=res(n,nw);struct h*h;struct stat s;int fd;CALL(3);if(!p||busy(p,nw))return 0;if(!stat(p,&s)&&S_ISDIR(s.st_mode)){err=212;return 0;}if(nw&&at(p,0)&&(at(p,0)->prot&5)){err=223;return 0;}fd=open(p,nw?O_RDWR|O_CREAT|O_TRUNC:O_RDWR,0666);if(fd<0&&!nw)fd=open(p,O_RDONLY);if(fd<0){seterr();return 0;}h=newh(p);h->fd=fd;h->excl=nw;return(BPTR)h;}
LONG Close(BPTR b){struct h*h=(void*)b;CALL(4);close(h->fd);delh(h);return-1;}
LONG Read(BPTR b,APTR p,LONG n){struct h*h=(void*)b;int r;CALL(5);r=read(h->fd,p,n);if(r<0)seterr();return r;}
LONG Write(BPTR b,APTR p,LONG n){struct h*h=(void*)b;int r;CALL(6);r=write(h->fd,p,n);if(r<0)seterr();return r;}
LONG Seek(BPTR b,LONG o,LONG m){struct h*h=(void*)b;LONG old=lseek(h->fd,0,SEEK_CUR);struct stat s;CALL(7);fstat(h->fd,&s);if(m==0)o+=old;if(m>0)o+=s.st_size;if(o<0||o>s.st_size){err=219;return-1;}lseek(h->fd,o,SEEK_SET);return old;}
LONG SetFileSize(BPTR b,LONG o,LONG m){struct h*h=(void*)b;CALL(8);if(ftruncate(h->fd,o)){seterr();return-1;}return o;}
BPTR CreateDir(STRPTR n){char*p=res(n,1);struct h*h;CALL(8);if(!p)return 0;if(mkdir(p,0777)){seterr();return 0;}h=newh(p);h->islock=h->excl=1;return(BPTR)h;}
LONG DeleteFile(STRPTR n){char*p=res(n,0);struct at*a;CALL(8);if(!p||busy(p,1))return 0;a=at(p,0);if(a&&(a->prot&1)){err=222;return 0;}if(remove(p))return seterr();if(a){a->prot=0;a->com[0]=0;}return-1;}
LONG Rename(STRPTR a,STRPTR b){char x[4096],*p=res(a,0),*q;struct stat s;struct at*t;CALL(8);if(!p)return 0;strcpy(x,p);q=res(b,1);if(!q)return 0;if(!stat(q,&s)&&strcmp(q,x)){err=203;return 0;}if(!strcmp(q,x)){q=strrchr(x,'/');static char y[4096];strcpy(y,x);strcpy(strrchr(y,'/')+1,strrchr(b,'/')+1);q=y;}if(busy(x,1))return 0;if(rename(x,q))return seterr();if((t=at(x,0))){free(t->p);t->p=strdup(q);}return-1;}
LONG SetProtection(STRPTR n,LONG v){char*p=res(n,0);CALL(8);if(!p||busy(p,0))return 0;at(p,1)->prot=v;return-1;}
LONG SetComment(STRPTR n,STRPTR v){char*p=res(n,0);CALL(8);if(!p||busy(p,0))return 0;strncpy(at(p,1)->com,v,79);return-1;}
LONG SetFileDate(STRPTR n,struct DateStamp*d){char*p=res(n,0);struct utimbuf u;CALL(8);if(!p||busy(p,0))return 0;u.actime=u.modtime=(8*365+2)*86400+d->ds_Days*86400+d->ds_Minute*60+d->ds_Tick/50;if(utime(p,&u))return seterr();return-1;}
LONG Info(BPTR l,struct InfoData*i){CALL(8);memset(i,0,sizeof*i);i->id_DiskState=82;i->id_NumBlocks=100000;i->id_BytesPerBlock=512;return-1;}
void*AllocDosObject(LONG t,void*x){return calloc(1,400);}void FreeDosObject(LONG t,void*p){free(p);}void*AllocVec(ULONG n,ULONG f){return calloc(1,n);}void FreeVec(void*p){free(p);}
