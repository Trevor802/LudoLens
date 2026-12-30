import json
pos=json.load(open('grid.json'))['pos']
AX=[(9,0),(-9,9),(0,-9)]
R,LIME,TEAL,CYAN,INDIGO,WINE,WHITE,GR=0,3,7,8,10,11,14,15
cell={}
def put(s,i,j,h,t):
    a,b=AX[s%3],AX[(s+1)%3]; k=(a[0]*i+b[0]*j,a[1]*i+b[1]*j)
    assert f'{k[0]},{k[1]}' in pos,(k,i,j)
    cell.setdefault(k+(h,),t)
def ring(r):  # whole ring in order, 6r cells
    return [(0,0,0)] if r==0 else [(s,i,j) for s in range(3) for i,j in [(r,j) for j in range(r+1)]+[(i,r) for i in range(r-1,0,-1)]]
def fill(r,h,t):
    for n,(s,i,j) in enumerate(ring(r)): put(s,i,j,h,t(n) if callable(t) else t)
# stem: hourglass energy column
for h in range(1,9): put(0,0,0,h,LIME)
fill(0,0,GR); fill(1,0,GR); fill(2,0,GR)
for h in (1,2,3,8): fill(1,h,INDIGO)
fill(2,1,WINE)
# saucer
for r in range(4): fill(r,9,INDIGO)
for r in range(5): fill(r,10,INDIGO)
fill(5,10,lambda n: LIME if n%5==0 else TEAL)
for r in range(4): fill(r,11,TEAL)
for r in range(3): fill(r,12,CYAN)
for r in range(2): fill(r,13,CYAN)
# crown: tall antenna plus three horns
for h in range(14,20): put(0,0,0,h,WINE if h<18 else LIME)
for s in range(3):
    for h in (12,13,14,15): put(s,3,0,h,WINE if h<15 else LIME)
# three spiral tentacles, sweeping from the water up to the hull
for s in range(3):
    path=[]
    for r,h,span in ((8,1,3),(7,2,3),(6,4,3),(5,6,3),(4,8,2)):
        rg=ring(r); start=s*2*r+(8-r)*r//4+1
        for q in range(span): path.append((rg[(start+q)%len(rg)],h+(q*2)//span))
    for (c,h) in path:
        for d in range(2): put(*c,h+d,WINE if (h+d)%2 else INDIGO)
# orbiting pods
for s in range(3):
    for h,t in ((12,LIME),(13,TEAL)): put(s,8,4,h,t)
    for h,t in ((6,CYAN),(7,LIME)): put(s,4,8,h,t)
out=[[*k,t] for k,t in sorted(cell.items(),key=lambda e:(e[0][2],e[0][0],e[0][1]))]
print(len(out),'height',max(c[2] for c in out))
open('alien_design.js','w').write('const STAGES='+json.dumps([out])+';\n')
