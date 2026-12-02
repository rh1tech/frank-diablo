#!/usr/bin/env python3
"""The engine's source, devilutionX/: DevilutionX 1.5.5 from its release, downloaded once to third_party/,
with our changes (patches/devilutionX.patch). devilutionX/ is not in the repository.

  tools/engine.py apply   make devilutionX/, or bring it up to date (the builds do this themselves)
  tools/engine.py save    after editing devilutionX/: write patches/devilutionX.patch from it
  tools/engine.py check   the patch gives exactly what is in devilutionX/

The patch holds our own lines only, none of upstream's: "= FILE SUM SUM" (sha256 before and after), then for each
change "@ LINE DELETED ADDED" (ADDED ends in "n": the last line has no line end), then the added lines. A line of
upstream's that is only moved or repeated is not quoted but pointed at: "~INDENT FILE LINE". "+ FILE SUM LINES" is
a new file of ours, whole; "lf" after a file's sums: its line ends are changed from CR LF to LF first."""
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib, os, re, subprocess, sys, tarfile, tempfile, urllib.request
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = 'devilutionX'; OUT = os.path.join(R, NAME); PATCH = os.path.join(R, 'patches', NAME + '.patch'); STAMP = os.path.join(OUT, '.applied')
UPSTREAM = 'DevilutionX 1.5.5'; SOURCE = ('.c', '.h', '.cpp', '.hpp'); MARKS = (b'frank-diablo', b'FRANK_DIABLO')
HEAD = '# Changes to DevilutionX 1.5.5 for frank-diablo: tools/engine.py\n'
URL = 'https://github.com/diasurgical/devilutionX/releases/download/1.5.5/devilutionx-src-fully-vendored.tar.xz'
SUM = 'f42379cdf098a351a2020d9e6de1840c76e09113c792f73c6df34dec26818b04'
TAR = os.path.join(R, 'third_party/devilutionx-1.5.5-src-fully-vendored.tar.xz')
# not used: the libraries this port does without, the phone and Xbox projects
LEFT_OUT = ('android-project', 'uwp-project', 'dist/libzt-src', 'dist/sdl_image-src', 'dist/asio-src', 'dist/libsodium-src',
            'dist/libpng-src', 'dist/googletest-src', 'dist/sdl2-src')

def upstream():
    if not os.path.exists(TAR):
        print(f'downloading {URL}', flush=True); tmp = TAR + '.part'; os.makedirs(os.path.dirname(TAR), exist_ok=True)
        with urllib.request.urlopen(URL) as r, open(tmp, 'wb') as f:
            while b := r.read(1 << 20): f.write(b)
        os.replace(tmp, TAR)
    if sha(read(TAR)) != SUM: sys.exit(f'{TAR}: not the file expected; delete it')
    o = {}
    with tarfile.open(TAR) as t:
        for m in t:
            k = m.name.partition('/')[2]
            if m.isfile() and not skip(k): o[k] = t.extractfile(m).read()
    return o
def sha(b): return hashlib.sha256(b).hexdigest()
def read(p):
    with open(p, 'rb') as f: return f.read()
def skip(k): return any(k == s or k.startswith(s + '/') for s in LEFT_OUT) or os.path.basename(k) == '.DS_Store'
def tree(root):
    o = {}
    for d, ds, fs in os.walk(root):
        ds[:] = [x for x in ds if x != '.git']
        for f in fs:
            p = os.path.join(d, f); k = os.path.relpath(p, root).replace(os.sep, '/')
            if f in ('.git', '.applied') or skip(k) or os.path.islink(p): continue
            o[k] = read(p)
    return o
def total(t): return sha(''.join(f'{k} {sha(t[k])}\n' for k in sorted(t)).encode())

def patched(up):
    t = dict(up); L = read(PATCH).split(b'\n'); i = 0
    while i < len(L):
        if not L[i] or L[i].startswith(b'#'): i += 1; continue
        w = L[i].decode().split(' '); lf = w[-1] == 'lf'; w = w[:-1] if lf else w; name = ' '.join(w[1:-2]); i += 1
        if w[0] == '+':                                   # a new file: SUM LINES
            n = int(w[-1].rstrip('n')); b = b''.join(x + b'\n' for x in L[i:i + n]); i += n
            t[name] = b[:-1] if w[-1].endswith('n') else b
        else:
            assert w[0] == '=', L[i - 1]
            if name not in t or sha(t[name]) != w[-2]: sys.exit(f'{name}: {UPSTREAM} is not the version the patch is for')
            a = lines(unix(t[name]) if lf else t[name]); o = []; at = 0
            while i < len(L) and L[i].startswith(b'@ '):
                _, n, dele, add = L[i].decode().split(' '); i += 1; n = int(n); bare = add.endswith('n'); add = int(add.rstrip('n'))
                o += a[at:n] + [full(x, up) + b'\n' for x in L[i:i + add]]; i += add; at = n + int(dele)
                if bare: o[-1] = o[-1][:-1]
            t[name] = b''.join(o + a[at:])
        if sha(t[name]) != (w[-2] if w[0] == '+' else w[-1]): sys.exit(f'{name}: the patch is damaged')
    return t
def unix(b): return b.replace(b'\r\n', b'\n')
def full(x, up):
    m = re.fullmatch(rb'~([st]*)(r?) (\S+) (\d+)', x)
    return m[1].replace(b's', b' ').replace(b't', b'\t') + lines(up[m[3].decode()])[int(m[4]) - 1].strip() + (b'\r' if m[2] else b'') if m else x
def pointer(up):
    where = {}
    for f in sorted(up):
        if f.endswith(SOURCE):
            for i, l in enumerate(lines(up[f])): where.setdefault(l.strip(), {}).setdefault(f, i + 1)
    def point(l, f):
        c = l.strip(); w = where.get(c); assert not l.startswith(b'~'), f
        ind = l[:len(l) - len(l.lstrip(b' \t'))]
        if len(c) < 12 or not w or l not in (ind + c + b'\n', ind + c + b'\r\n'): return l
        g = f if f in w else min(w); return b'~' + ind.replace(b' ', b's').replace(b'\t', b't') + (b'r' if l.endswith(b'\r\n') else b'') + f' {g} {w[g]}\n'.encode()
    return point
def lines(b): return re.findall(rb'[^\n]*\n|[^\n]+$', b)

def apply():
    up = upstream(); key = sha(read(PATCH) + total(up).encode()); have = tree(OUT) if os.path.isdir(OUT) else {}
    old = read(STAMP).decode().split() if os.path.exists(STAMP) else None
    if have and old and old[0] == key: return             # up to date, or being edited
    new = patched(up)
    if have and total(have) != total(new) and (not old or old[1] != total(have)):
        sys.exit(f'{NAME}/ has changes that are in no patch: tools/engine.py save keeps them; delete {NAME}/ to drop them')
    for k in have:
        if k not in new: os.unlink(os.path.join(OUT, k))
    n = 0
    for k, b in new.items():
        if have.get(k) != b:
            p = os.path.join(OUT, k); os.makedirs(os.path.dirname(p), exist_ok=True); n += 1
            with open(p, 'wb') as f: f.write(b)
    os.makedirs(OUT, exist_ok=True)
    with open(STAMP, 'w') as f: f.write(f'{key} {total(new)}\n')
    print(f'{NAME}/: {len(new)} files, {n} written')

def tolf(u, t): return b'\r\n' in u and b'\r\n' not in t
def diff(up, t, a, b):
    """The patch's text, and each changed file's lines added and removed; a and b: the two trees' folders."""
    o = [HEAD.encode()]; st = []; point = pointer(up)
    gone = sorted(set(up) - set(t))
    if gone: sys.exit('files removed, which the patch cannot hold: ' + ', '.join(gone[:5]))
    for k in sorted(t):
        l = lines(t[k])
        if k not in up:
            bare = bool(l) and not l[-1].endswith(b'\n')
            o += [f'+ {k} {sha(t[k])} {len(l)}{"n" if bare else ""}\n'.encode(), *l] + ([b'\n'] if bare else []); st.append((k, len(l), None)); continue
        if t[k] == up[k]: continue
        if not any(m in t[k] for m in MARKS): sys.exit(f'{NAME}/{k}: a change is not marked ' + ' or '.join(m.decode() for m in MARKS))
        d = subprocess.run(['git', '-c', 'core.autocrlf=false', 'diff', '--no-index', '--no-color', '--no-ext-diff', '--text', '-U0', os.path.join(a, k), os.path.join(b, k)], capture_output=True).stdout
        o.append(f'= {k} {sha(up[k])} {sha(t[k])}{" lf" if tolf(up[k], t[k]) else ""}\n'.encode()); na = nr = 0
        for m in re.finditer(rb'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@', d, re.M):
            s, x, c, y = int(m[1]), int(m[2] or 1), int(m[3]), int(m[4] or 1); add = l[c - 1:c - 1 + y] if y else []; bare = bool(add) and not add[-1].endswith(b'\n')
            o.append(f'@ {s - 1 if x else s} {x} {y}{"n" if bare else ""}\n'.encode()); o += add + [b'\n'] if bare else [point(z, k) for z in add]
            na += y; nr += x
        st.append((k, na, nr))
    return b''.join(o), st

def save():
    up = upstream(); t = tree(OUT)
    with tempfile.TemporaryDirectory() as tmp:             # upstream's files as they are, for git diff
        for k in t:
            if k in up and t[k] != up[k]:
                p = os.path.join(tmp, k); os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, 'wb') as f: f.write(unix(up[k]) if tolf(up[k], t[k]) else up[k])
        o, st = diff(up, t, tmp, OUT)
    os.makedirs(os.path.dirname(PATCH), exist_ok=True)
    with open(PATCH, 'wb') as f: f.write(o)
    check()
    with open(STAMP, 'w') as f: f.write(f'{sha(o + total(up).encode())} {total(t)}\n')
    print(f'{os.path.relpath(PATCH, R)}: {len(st)} files, {len(o)} bytes')
def check():
    a = patched(upstream()); b = tree(OUT); bad = [k for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)]
    if bad: sys.exit(f'the patch and {NAME}/ differ: ' + ', '.join(bad[:5]))
if __name__ == '__main__':
    f = {'apply': apply, 'save': save, 'check': check}.get(sys.argv[1] if len(sys.argv) == 2 else '')
    f() if f else sys.exit(__doc__)
