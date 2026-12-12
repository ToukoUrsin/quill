import sys
def lev(a,b):
    d=list(range(len(b)+1))
    for i in range(1,len(a)+1):
        p,d[0]=d[0],i
        for j in range(1,len(b)+1): p,d[j]=d[j],min(d[j]+1,d[j-1]+1,p+(a[i-1]!=b[j-1]))
    return d[len(b)]
for f in sys.argv[1:]:
    R=[l.rstrip('\n').split('\t') for l in open(f) if l.count('\t')>=5]
    for half in (0,1,2):
        S=[r for k,r in enumerate(R) if half==0 or (k%2==0)==(half==1)]
        ce=[0,0]; we=[0,0]; nc=0; nw=0; perfect=[0,0]
        for name,e1,e2,truth,raw,lm in S:
            tw=truth.replace('~',' ~').replace('?',' ?').replace(',',' ,').split('>'); 
            for k,t in enumerate((raw,lm)):
                ce[k]+=lev(t,truth); w=t.replace('~',' ~').replace('?',' ?').replace(',',' ,').split('>'); we[k]+=lev(w,tw); perfect[k]+= t==truth
            nc+=len(truth); nw+=len(tw)
        print(f, 'half',half, 'n',len(S), 'CER %.4f -> %.4f'%(ce[0]/nc,ce[1]/nc), 'WER %.4f -> %.4f'%(we[0]/nw,we[1]/nw), 'perfect',perfect, 'chars',nc,'words',nw)
