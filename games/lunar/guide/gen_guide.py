#!/usr/bin/env python3
"""gen_guide.py EXITS.json > ../guide_data.h    goals.txt + the exits of all maps -> tables for the guide.
EXITS.json comes from the reader's own disc (maps are read, exits and connected parts found, numbers only):
  {"exits": [[from area, map, part, to area, map, part, r0, c0, r1, c1], ...], "same": [[area, map, map it is a copy of], ...],
   "goal": {"area.map row,col": part, ...}}"""
import json, sys, os
J = json.load(open(sys.argv[1])); here = os.path.dirname(os.path.abspath(__file__))
same = {(a, m): c for a, m, c in J['same']}
mid = lambda a, m: (a - 0x28) * 32 + same.get((a, m), m)
nodes = {}; ex = []
node = lambda a, m, p: nodes.setdefault((mid(a, m), p), len(nodes))
goals = []
for l in open(here + '/goals.txt'):
    l = l.strip()
    if not l or l[0] == '#': continue
    done, where, text, hint = [x.strip() for x in l.split('|')]
    w = where.split(); a, m = w[0].split('.'); a = int(a, 16); m = int(m); r, c = map(int, w[1].split(',')) if len(w) > 1 else (-1, -1)
    kind = done[0]; opt = '?' in done; early = '~' in done; n = int(done.strip('fip?~'))
    goals.append((kind, n, 0 if kind != 'f' or opt or early else 1, mid(a, m), node(a, m, J['goal'][' '.join(w)]), r, c, text, hint))
for a, m, p, b, n, q, r0, c0, r1, c1 in J['exits']: ex.append((node(a, m, p), node(b, n, q), r0, c0, r1, c1))
ex = sorted(set(ex))
print('// made by guide/gen_guide.py from guide/goals.txt: the exits of all maps and the story as a list of goals')
print('#define GMAP(area, map) (((area) - 0x28) * 32 + (map))')
print('static const struct { uint16_t map, as; } g_same[] = {'); print(' '.join('{%d,%d},' % ((a - 0x28) * 32 + m, mid(a, m)) for a, m in sorted(same))); print('};')
print('static const uint16_t g_node[] = {')
l = sorted(nodes, key=nodes.get)
for i in range(0, len(l), 24): print(','.join(str(x[0]) for x in l[i:i + 24]) + ',')
print('};\nstatic const GuideExit g_exit[] = {')
for i in range(0, len(ex), 6): print(' '.join('{%d,%d,%d,%d,%d,%d},' % e for e in ex[i:i + 6]))
print('};\nstatic const struct { char kind; uint8_t proves; uint16_t n, map, node; int16_t row, col; const char *what, *hint; } g_goal[] = {')
for k, n, p, m, o, r, c, t, h in goals: print("{'%s',%d,%d,%d,%d,%d,%d,%s,%s}," % (k, p, n, m, o, r, c, json.dumps(t), json.dumps(h)))
print('};')
