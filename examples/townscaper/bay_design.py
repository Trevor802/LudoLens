import json,math,random
random.seed(11)
pos={tuple(map(int,k.split(','))):v for k,v in json.load(open('grid.json'))['pos'].items()}
RED,ORANGE,YEL,LIME,GREEN,_,_,TEAL,CYAN,BLUE,INDIGO,WINE,BEIGE,GREY,WHITE,GR=range(16)
def seg(p,a,b):
    dx,dy=b[0]-a[0],b[1]-a[1]; t=max(0,min(1,((p[0]-a[0])*dx+(p[1]-a[1])*dy)/(dx*dx+dy*dy)))
    return math.dist(p,(a[0]+t*dx,a[1]+t*dy))
def poly(p,L): return min(seg(p,a,b) for a,b in zip(L,L[1:]))
near=lambda q,avoid=():min((k for k in pos if k not in avoid),key=lambda k:math.dist(pos[k],q))
def line(L,step=.3):       # vertices nearest to a polyline, in order
    o=[]
    for a,b in zip(L,L[1:]):
        n=int(math.dist(a,b)/step)+1
        for i in range(n+1):
            k=near((a[0]+(b[0]-a[0])*i/n,a[1]+(b[1]-a[1])*i/n))
            if k not in o:o.append(k)
    return o
cell={}
def put(k,h,t): cell[k+(h,)]=t
def col(k,hs,t):
    for h in hs: put(k,h,t(h) if callable(t) else t)
spine=[(-8.5,-6),(-8.8,-1),(-6,3.6),(-.5,5.6),(5,4.2),(8.3,.8)]
SUM=(-5.5,5.5)
land=[k for k,p in pos.items() if poly(p,spine)<2.1+1.5*math.exp(-(math.dist(p,SUM)/4)**2)+.35*math.sin(1.7*p[0]+p[1])]
for k in land: put(k,0,GR)
lane=line(spine)
lane+=line([(-6,3.6),(-4.2,1.5)])+line([(5,4.2),(4.4,2)])     # alleys down to the water
# cathedral on the high side
nave=line([(-7.6,5.6),(-5,7.3)])+line([(-7,4.9),(-4.4,6.5)])
nave=[k for k in dict.fromkeys(nave) if k not in lane]; tower=near((-4,7.2),lane)
for k in nave: put(k,0,GR); col(k,range(1,8),WHITE)
put(tower,0,GR); col(tower,range(1,15),lambda h:WHITE if h<12 else WINE)
used=set(lane)|set(nave)|{tower}
clock=near((2.6,3.2),used); used.add(clock); put(clock,0,GR); col(clock,range(1,10),lambda h:RED if h<8 else WHITE)
# houses: irregular plots, one colour and height each
free=[k for k in land if k not in used]; random.shuffle(free); seeds=[]
for k in free:
    if all(math.dist(pos[k],pos[s])>1.45 for s in seeds): seeds.append(k)
plot={}
for s in seeds:
    x,y=pos[s]; hill=1.1+5.0*math.exp(-(math.dist((x,y),SUM)/4.2)**2)
    pal=[TEAL,CYAN,WHITE,BLUE] if x<-6.5 and y<1 else [WINE,ORANGE,YEL,INDIGO] if x>3.5 else [ORANGE,RED,YEL,BEIGE,ORANGE]
    plot[s]=(max(1,round(hill+random.uniform(-.7,1.2))),random.choice(pal),random.random()<.1)
for k in free:
    h,t,garden=plot[min(seeds,key=lambda s:math.dist(pos[s],pos[k]))]
    if not garden: col(k,range(1,h+1),t)
# houses bridging the lane
for q,t in (((-8.8,-2.5),WHITE),((-3,4.7),BEIGE),((6.8,2.3),WINE)):
    k=near(q); put(k,2,t); put(k,3,t)
# harbour: crooked pier, boat sheds and stilt huts
for k in line([(-6.8,-3),(-3.6,-3.6),(-1.8,-2.2)]): put(k,0,GR)
for q,h,t in (((-1,-2),2,TEAL),((-3.2,-4.6),1,RED),((-.6,1.2),1,YEL),((.4,.7),1,CYAN),((1.6,-.6),1,ORANGE)):
    k=near(q); [put(k,i,t) for i in range(1,h+1) if k+(i,) not in cell]
# viaduct out to the lighthouse islet
isl=(8.2,-7.2)
for k in [k for k in pos if math.dist(pos[k],isl)<1.35]: put(k,0,GR)
L=near(isl)
for k in line([(8.5,-.6),(9.3,-3.5),(8.2,-7.2)]):
    if k!=L: cell.setdefault(k+(2,),BEIGE)
col(L,range(1,9),lambda h:RED if h%2 else WHITE)
keeper=near((7.3,-7.7),{L}); put(keeper,1,WHITE)
out=sorted(([*k,t] for k,t in cell.items()),key=lambda e:(e[2],math.hypot(*pos[(e[0],e[1])])))
print(len(out),'land',len(land),'max h',max(e[2] for e in out),'extent',max(math.hypot(*pos[(e[0],e[1])]) for e in out))
s='const STAGES='+json.dumps([out])+';\n'
b=open('alien_build.js').read(); i=b.index('const STAGES='); j=b.index('\n',i)+1
open('bay_build.js','w').write(b[:i]+s+b[j:])
