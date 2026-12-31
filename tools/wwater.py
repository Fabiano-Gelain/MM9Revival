"""F5.7a water census: every world polygon whose texture names water (or ocean, slime, lava, fountain, river).

Usage: py -3 tools/wwater.py <dir with extracted *.DAT (rez.py extract WORLDS.REZ)>
Prints world, polygon count, model name (digits stripped), surface flags, texture; then totals by flags/texture.
       py -3 tools/wwater.py --runtime <WORLD.DAT> <log>: the log's "water:" census (sun_view, world load) must equal
       the file's polygons with a sprites\\water\\ texture, per model|texture|flags; exit 0 = equal.
       py -3 tools/wwater.py --draws <log>: census groups by share of triangle centers on water polygons ("water:
       census" lines); water >= 75%, other <= 5%; exit 0 = at least one water group and no group in between.
"""
import sys,glob,os,collections,re
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import wgeom


def runtime(dat,log):
    w=wgeom.read_world(open(dat,'rb').read()); f=collections.Counter()
    for m in w['models']:
        for p in m['polies']:
            s=m['surfaces'][p['surface']]; t=m['textures'][s['tex']]
            if 'sprites\\water\\' in t.lower() or ('spritetextures\\water\\' in t.lower() and s['flags']&8): f['%s|%s|%x'%(m['name'],t,s['flags'])]+=1
    r={}
    for l in open(log,errors='replace'):
        mm=re.search(r'water:   (.*) polygons (\d+)',l)
        if mm: r[mm.group(1)]=int(mm.group(2))
    keys=sorted(set(f)|set(r)); bad=[k for k in keys if f.get(k)!=r.get(k)]
    for k in bad: print('  DIFF',k,'file',f.get(k),'ram',r.get(k))
    print('wwater runtime %s sets %u diff %u'%(os.path.basename(dat),len(keys),len(bad)))
    return 0 if keys and not bad else 1


def draws(log):
    tot={};on=collections.Counter();key={};site={}
    for l in open(log,errors='replace'):
        mm=re.search(r'water: census g(\d+) points (\d+) on water (\d+): (.*)',l)
        if mm:
            g=int(mm.group(1)); tot[g]=int(mm.group(2)); on[g]+=int(mm.group(3)); key[g]=mm.group(4).strip()
        mm=re.search(r'render11 census: g(\d+) first \d+ draws \d+ verts \d+ z \S+ sites (\w+)',l)
        if mm: site[int(mm.group(1))]=mm.group(2)
    water=mid=0
    for g in sorted(tot):
        f=on[g]/tot[g]; kind='WATER' if f>=0.75 else ('other' if f<=0.05 else 'UNCLEAR')
        water+=kind=='WATER'; mid+=kind=='UNCLEAR'
        print('  g%d site %s %u/%u %.0f%% %s %s'%(g,site.get(g,'?'),on[g],tot[g],100*f,kind,key[g]))
    print('wwater draws water groups %u unclear %u'%(water,mid))
    return 0 if water and not mid else 1


if len(sys.argv)==3 and sys.argv[1]=='--draws':
    sys.exit(draws(sys.argv[2]))
if len(sys.argv)==4 and sys.argv[1]=='--runtime':
    sys.exit(runtime(sys.argv[2],sys.argv[3]))
tot=collections.Counter()
for fn in sorted(glob.glob(sys.argv[1]+'/*.DAT')):
    w=wgeom.read_world(open(fn,'rb').read())
    c=collections.Counter()
    for m in w['models']:
        for p in m['polies']:
            s=m['surfaces'][p['surface']]
            t=m['textures'][s['tex']] if s['tex']<len(m['textures']) else '?'
            tl=t.lower()
            if 'water' in tl or 'ocean' in tl or 'slime' in tl or 'lava' in tl or 'fount' in tl or 'river' in tl:
                c[(m['name'].rstrip('0123456789'),'%05x'%s['flags'],t)]+=1
    for k,v in sorted(c.items()): print(os.path.basename(fn)[:-4],v,*k); tot[k[1:]]+=v
print('--- by flags/texture')
for k,v in sorted(tot.items()): print(v,*k)
