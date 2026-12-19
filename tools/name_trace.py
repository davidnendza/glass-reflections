# name_trace.py [trace_dir] [shader_dir] : make a frame trace readable (development build: build.bat dev,
# [debug] trace=1, Ctrl+Shift+F9). trace_dir defaults to <mod folder>\glass_trace; shader_dir to the game's
# rom\graphics\shaders (edit the default below for your Steam path).
#
# The mod dumps every traced program's sources as prog_<id>.vert/.frag. This names each program after the rom shader
# files it was built from (best line overlap; the game adds defines and pastes includes, so it's never exact), then
# writes next to frames.txt:
#   programs.txt  id -> vertex/fragment file names + match score
#   passes.txt    each frame as a list of passes (runs of the same program merged), with draws, targets, inputs
#   textures.txt  every texture: size, format, which passes write it and which read it
import os, re, sys
from collections import defaultdict, OrderedDict

trace_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.environ['LOCALAPPDATA'], 'swml', 'mods', 'glass_reflections', 'glass_trace')
shader_dir = sys.argv[2] if len(sys.argv) > 2 else r'D:\Steam\steamapps\common\Stormworks\rom\graphics\shaders'


def lines(text):
    out = set()
    for ln in text.replace('\r', '').split('\n'):
        ln = re.sub(r'\s+', ' ', ln.split('//')[0]).strip()
        if len(ln) > 6 and ln not in ('{', '}', 'else', 'return;'):
            out.add(ln)
    return out


rom = {}
for name in os.listdir(shader_dir):
    if name.endswith(('.glslf', '.glslv')):
        rom[name] = lines(open(os.path.join(shader_dir, name), encoding='utf-8', errors='replace').read())


def best(src, ext):
    s = lines(src)
    scored = []
    for name, rl in rom.items():
        if not name.endswith(ext) or not rl:
            continue
        hit = len(rl & s)
        # share of the rom file found in the program, minus a little for program lines the file lacks
        score = hit / len(rl) - 0.25 * (len(s) - hit) / max(len(s), 1)
        scored.append((score, name))
    scored.sort(reverse=True)
    return scored or [(0.0, '?')]


progs = {}
for fn in os.listdir(trace_dir):
    m = re.match(r'prog_(\d+)\.(vert|frag)$', fn)
    if not m:
        continue
    pid, kind = int(m.group(1)), m.group(2)
    src = open(os.path.join(trace_dir, fn), encoding='utf-8', errors='replace').read()
    progs.setdefault(pid, {})[kind] = best(src, '.glslf' if kind == 'frag' else '.glslv')
# Many vertex files are identical copies: on a tie, prefer the one named like the fragment file.
for p in progs.values():
    f = p.get('frag', [(0.0, '?')])[0]
    vs = p.get('vert', [(0.0, '?')])
    want = f[1].rsplit('.', 1)[0] + '.glslv'
    same = [x for x in vs if x[1] == want and x[0] >= vs[0][0] - 0.01]
    p['frag'] = f
    p['vert'] = same[0] if same else vs[0]


def pname(pid):
    p = progs.get(pid)
    if not p:
        return 'none' if pid == 0 else 'prog%d' % pid
    f = p.get('frag', (0, '?'))
    v = p.get('vert', (0, '?'))
    base = f[1].rsplit('.', 1)[0]
    if v[1].rsplit('.', 1)[0] != base:
        base += '(' + v[1].rsplit('.', 1)[0] + '.v)'
    return base + ('?' if f[0] < 0.5 else '')


with open(os.path.join(trace_dir, 'programs.txt'), 'w', encoding='utf-8') as o:
    for pid in sorted(progs):
        p = progs[pid]
        o.write('%6d  %-28s frag %-28s %.2f  vert %-28s %.2f\n' % (
            pid, pname(pid), p.get('frag', (0, '?'))[1], p.get('frag', (0, '?'))[0], p.get('vert', (0, '?'))[1],
            p.get('vert', (0, '?'))[0]))

frames = []      # list of lists of events
textures = {}
writers = defaultdict(OrderedDict)
readers = defaultdict(OrderedDict)
for ln in open(os.path.join(trace_dir, 'frames.txt'), encoding='utf-8'):
    ln = ln.rstrip('\n')
    if ln.startswith('F '):
        frames.append([])
    elif ln.startswith('T '):
        _, t, w, h, fmt = ln.split()
        textures[t] = (w, h, fmt)
    elif ln.startswith('U ') and frames:
        m = re.match(r'U \d+ prog=(\d+) draws=(\d+) verts=(\d+) (.*)', ln)
        pid, draws, verts, rest = int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)
        if draws == 0:
            continue
        out = re.search(r'out=\[([^\]]*)\]', rest)
        inp = re.search(r'in=\[([^\]]*)\]', rest)
        fbo = re.search(r'fbo=(\d+) vp=(\S+)', rest)
        frames[-1].append(['U', pid, draws, verts, fbo.group(1) + ' ' + fbo.group(2) if fbo else '',
                           out.group(1) if out else '', inp.group(1) if inp else ''])
    elif ln[:2] in ('C ', 'B ', 'K ') and frames:
        frames[-1].append([ln])

with open(os.path.join(trace_dir, 'passes.txt'), 'w', encoding='utf-8') as o:
    for fi, ev in enumerate(frames):
        o.write('==== frame %d ====\n' % fi)
        merged = []
        for e in ev:
            if e[0] == 'U' and merged and merged[-1][0] == 'U' and merged[-1][1] == e[1] and merged[-1][5] == e[5]:
                merged[-1][2] += e[2]
                merged[-1][3] += e[3]
                for kv in e[6].split(','):
                    if kv and kv not in merged[-1][6].split(','):
                        merged[-1][6] += ',' + kv
            else:
                merged.append(list(e))
        for i, e in enumerate(merged):
            if e[0] != 'U':
                o.write('%4d   %s\n' % (i, e[0]))
                continue
            name = pname(e[1])
            o.write('%4d %-30s draws %-5d verts %-8d fbo/vp %-14s out [%s]  in [%s]\n' % (i, name, e[2], e[3], e[4], e[5], e[6]))
            if fi == 0:
                for kv in e[5].split(','):
                    if '=t' in kv:
                        writers[kv.split('=')[1]][name] = 1
                for kv in e[6].split(','):
                    if '=t' in kv:
                        readers[kv.split('=')[1]][name + ':' + kv.split('=')[0]] = 1

with open(os.path.join(trace_dir, 'textures.txt'), 'w', encoding='utf-8') as o:
    o.write('# from frame 0\n')
    for t in sorted(set(writers) | set(readers) | set(textures), key=lambda x: int(x[1:]) if x[1:].isdigit() else 0):
        w, h, fmt = textures.get(t, ('?', '?', '?'))
        o.write('%-7s %5sx%-5s %-7s written by: %s\n        read by: %s\n' % (
            t, w, h, fmt, ', '.join(writers[t]) or '-', ', '.join(readers[t]) or '-'))

print('named %d programs, %d frames -> programs.txt, passes.txt, textures.txt in %s' % (len(progs), len(frames), trace_dir))
