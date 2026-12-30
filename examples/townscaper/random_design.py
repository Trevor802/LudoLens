# usage: python random_design.py [seed]   (no seed = fresh randomness from the OS)
import json,math,random,secrets,sys
seed=int(sys.argv[1]) if len(sys.argv)>1 else secrets.randbits(48)
R=random.Random(seed); g=json.load(open('grid.json'))
key=lambda s:tuple(map(int,s.split(',')))
pos={key(k):v for k,v in g['pos'].items() if math.hypot(*v)<12.5}
nb={k:set() for k in pos}
for q in g['quads']:
    q=[key(v) for v in q]
    for a,b in zip(q,q[1:]+q[:1]):
        if a in nb and b in nb: nb[a].add(b); nb[b].add(a)
target=R.randint(120,600)      # how many blocks
up=R.uniform(.1,.7)            # chance to grow vertically rather than sideways
mutate=R.random()**2           # chance that a new block changes colour
recent=R.random()              # chance to keep growing from the newest blocks (tendrils vs. lumps)
cell={}; order=[]
def add(k,h,t):
    cell[k+(h,)]=15 if h==0 else t; order.append((k,h,t))
for _ in range(R.randint(1,5)): add(R.choice(sorted(pos)),0,R.randrange(15))
while len(cell)<target:
    k,h,t=R.choice(order[-12:]) if R.random()<recent else R.choice(order)
    if R.random()<up: h+=R.choice((1,1,-1))
    elif nb[k]: k=R.choice(sorted(nb[k]))
    if h<0 or h>40 or k+(h,) in cell: continue
    add(k,h,R.randrange(15) if R.random()<mutate else t)
out=sorted(([*k,t] for k,t in cell.items()),key=lambda e:(e[2],math.hypot(*pos[(e[0],e[1])])))
print(f'seed {seed} blocks {len(out)} height {max(e[2] for e in out)} up {up:.2f} mutate {mutate:.2f} recent {recent:.2f}')
b=open('alien_build.js').read(); i=b.index('const STAGES='); j=b.index('\n',i)+1
open('random_build.js','w').write(b[:i]+'const STAGES='+json.dumps([out])+';\n'+b[j:])
