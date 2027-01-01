from PIL import Image
import sys
def col(i):return (i&255,255-i,(i*7)&255)
def bits(v,sh):
    r=0
    for k in range(4): r|=(v>>(2*k+sh)&1)<<k
    return r
for n in range(14):
    s=min(n,9) if n<10 else 7; hi=n==10; ham=n==11; dp=n==12; lo=n==13
    im=Image.open('/tmp/ag%02d.ppm'%n).convert('RGB');px=im.load()
    res={1:1,3:2,9:1}.get(s,0) or hi;res=int(res);d={5:6,9:4}.get(s,8);w=320<<res
    def f(x,y):
        if x<0:return 0
        if s==2:return ((x*5+y*3)&0xfc)|((x//2+y)&3)
        if s==5:return ((x*5+y*3)&15)|((x//2+y)&3)<<4
        return (x+y*3)&((1<<d)-1)
    best=None
    for ph in ((0,1) if s==3 else (0,)):
      bad=0;first=None;mx=0
      for y in range(64):
        line=[];last=col(0)
        for x in range(w):
            v=f(x,y)
            if s in(2,5) or ham:
                if s!=5: c,dd=v&3,v>>2; m=lambda o:(dd<<2)|(o&3); pi=dd
                else: c,dd=v>>4,v&15; m=lambda o:dd<<4; pi=dd
                r,g,b=last
                last=col(pi) if c==0 else (r,g,m(b)) if c==1 else (m(r),g,b) if c==2 else (r,m(g),b)
                line.append(last)
            elif s==4 or dp: a,b=bits(v,0),bits(v,1); line.append(col(a if a else (16+b if b else 0)))
            elif s==6: line.append(col(v^0xa5))
            elif s==8: line.append(col((f(x-52,y)&0x55)|(f(x-3,y)&0xaa)))
            else: line.append(col(v))
        out=[line[(X<<res)>>1] if res<2 else line[X*2+ph] for X in range(640)]
        if s==7:
            for i in(1,0):
                yy=y-(8+i*4)
                if 0<=yy<32:
                    for k in range(64):
                        a=0xaaaa^(yy*0x1111)&0xffff;b=0xcccc^((k//16)<<8)
                        v=(a>>(15-k%16)&1)|(b>>(15-k%16)&1)<<1
                        if v:
                            X=2*(40+i*80+1)+(k*2 if lo else k); out[X]=col((0xe0 if i==0 else 0xf0)+v)
                            if lo: out[X+1]=out[X]
        for X in range(640):
            p=px[42+X,74+2*y]
            e=max(abs(a-b) for a,b in zip(p,out[X]))
            if e: bad+=1;mx=max(mx,e); first=first or (X,y,p,out[X])
      if best is None or bad<best[0]:best=(bad,mx,first)
    print(n,s,'bad %d max %d'%best[:2],best[2])
# 14 FMODE 2 = picture 1, 15 BSCAN2: lines of picture 0 shown twice, 16 SSCAN2
def load(n): return Image.open('/tmp/ag%02d.ppm'%n).convert('RGB').load()
a,b=load(14),load(1)
print('fmode 2', sum(a[42+x,74+2*y]!=b[42+x,74+2*y] for y in range(64) for x in range(640)))
a,b=load(15),load(0)
print('bscan2', [sum(a[42+x,74+2*y]!=b[42+x,74+2*((y+k)//2)] for y in range(2,62) for x in range(640)) for k in (0,1)])
a,b,c=load(16),load(7),load(0)
bad=0
for i in (0,1):
    top=8+i*4
    for y in range(64-top):
        for x in range(2*(40+i*80+1),2*(40+i*80+1)+64):
            p=b[42+x,74+2*(top+y//2)]; q=c[42+x,74+2*(top+y//2)]
            want=p if p!=q else c[42+x,74+2*(top+y)]
            bad+=a[42+x,74+2*(top+y)]!=want
print('sscan2', bad)
