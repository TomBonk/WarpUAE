import numpy as np,sys
a=np.fromfile(sys.argv[1],'>i2').reshape(-1,2).astype(float); fs=44100
clk=3546895; per=300; fr=[clk/per/(2*h) for h in(32,16,9,5)]; W=1764; hop=441
win=np.hanning(W)/W*2; t=np.arange(W)/fs
n=(len(a)-W)//hop
X=np.zeros((4,n))
for ch in range(4):
    e=np.exp(-2j*np.pi*fr[ch]*t)*win; s=0 if ch in(0,3) else 1
    x=a[:,s]
    for i in range(n): X[ch,i]=abs((x[i*hop:i*hop+W]*e).sum())
tot=X.sum(0); act=np.convolve(tot>0.05*tot.max(),np.ones(60),'same')>0
# segments
seg=[];i=0
while i<n:
    if act[i]:
        j=i
        while j<n and act[j]: j+=1
        if j-i>200: seg.append((i+30,j-30))
        i=j
    else: i+=1
for k,(i,j) in enumerate(seg):
    r=[]
    for ch in range(4):
        x=X[ch,i:j]; ref=X[ch].max(); m=int(round((j-i)/16))
        v=[x[q*16+4:q*16+14].mean()/ref for q in range(m) if len(x[q*16+4:q*16+14])]
        r.append('%2d/%2d min %.2f'%(sum(z>0.6 for z in v),len(v),min(v[1:-3] or [0])))
    print('segment',k,'len %.2fs'%((j-i)/100),' | '.join(r))
