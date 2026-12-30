import json
g=json.load(open('grid.json'));pos=g['pos']
AX=[(9,0),(-9,9),(0,-9)]
W,R,O,Y,T,B,BE,GR=14,0,1,2,7,9,12,15
S=[{} for _ in range(5)]   # stages: (x,y,h)->type
cell={}
def put(st,s,i,j,h,t):
    a,b=AX[s],AX[(s+1)%3]; k=(a[0]*i+b[0]*j,a[1]*i+b[1]*j)
    assert f'{k[0]},{k[1]}' in pos,(k,i,j)
    if k+(h,) in cell: return
    cell[k+(h,)]=t; S[st][k+(h,)]=t
for s in range(3):
    # axis (i,0) belongs to sector s, so j runs 0.. and i runs 1..
    C=lambda r:[(r,j) for j in range(r+1)]+[(i,r) for i in range(r-1,0,-1)]
    for r in range(0,6):
        for i,j in (C(r) if r else [(0,0)]): put(0,s,i,j,0,GR)
    # keep
    for h in range(1,14): put(1,s,0,0,h,W if h<11 else R)
    for h in range(1,9): put(1,s,1,0,h,W)
    for h in range(1,7): put(1,s,1,1,h,W)
    # curtain wall, towers, gates
    for i,j in C(4):
        if (i,j)==(4,0): 
            for h in range(1,8): put(2,s,i,j,h,BE if h<7 else R)
        elif (i,j)==(0,4): pass
        elif (i,j)==(4,4):
            for h in range(1,7): put(2,s,i,j,h,BE if h<6 else B)
        else:
            for h in (1,2):
                if (i,j)==(4,2) and h==1: continue
                put(2,s,i,j,h,BE)
    # sky bridges keep -> axis towers
    for i in (2,3): put(3,s,i,0,5,W)
    # lower town
    town=[(3,T),(1,O),None,(2,R),(1,Y),(2,O),(3,B),(2,T),(1,Y),None,(1,R),(2,O)]
    for (i,j),v in zip(C(6),town):
        put(4,s,i,j,0,GR)
        if v:
            for h in range(1,v[0]+1): put(4,s,i,j,h,v[1])
    # pier, lighthouse, stilt huts
    put(4,s,7,2,0,GR); put(4,s,8,2,0,GR)
    for h in range(1,5): put(4,s,8,2,h,R if h%2 else W)
    put(4,s,7,6,1,O); put(4,s,7,7,1,T)
# sort each stage bottom-up
out=[[[*k,t] for k,t in sorted(st.items(),key=lambda e:(e[0][2],e[0][0],e[0][1]))] for st in S]
print([len(s) for s in out],sum(map(len,out)))
open('design.js','w').write('const STAGES='+json.dumps(out)+';\n')
