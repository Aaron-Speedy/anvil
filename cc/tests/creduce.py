#!/usr/bin/env python3
# Reduce a C program on which avcc and gcc disagree, by deleting lines
# (ddmin over line chunks). The reduced program must still agree between
# gcc -O0, gcc -O1 and clang -O0 (a weak guard against undefined
# behaviour) and still disagree with avcc.
#   cc/tests/creduce.py AVCC prog.c out.c [cflags...]
import subprocess, sys, os, tempfile
avcc, src, dst = sys.argv[1:4]
flags = sys.argv[4:]
work = tempfile.mkdtemp(dir=os.environ.get('TMPDIR', '/tmp'))

def run(cmd, timeout=10):
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=timeout)
        return r.returncode, r.stdout
    except subprocess.TimeoutExpired:
        return -999, b''

def outputs(cc, opt, path, exe):
    rc, _ = run([cc, opt, '-w', '-o', exe, path] + flags + ['-lm'], 60)
    if rc != 0:
        return None
    rc, out = run([exe], 3)
    return None if rc == -999 else (rc, out)

def bad(lines):
    path = os.path.join(work, 't.c')
    with open(path, 'w') as f:
        f.writelines(lines)
    g0 = outputs('gcc', '-O0', path, os.path.join(work, 'g0'))
    if g0 is None:
        return False
    if outputs('gcc', '-O1', path, os.path.join(work, 'g1')) != g0:
        return False
    if not os.environ.get('REDUCE_FAST') and outputs('clang', '-O0', path, os.path.join(work, 'c0')) != g0:
        return False
    a = outputs(avcc, '-O0', path, os.path.join(work, 'a'))
    return a != g0

lines = open(src).readlines()
assert bad(lines), 'the program does not show the problem'
# REDUCE_RANGE=a:b: only lines a..b (1-based) are candidates, the rest kept
lo, hi = 1, len(lines)
if os.environ.get('REDUCE_RANGE'):
    lo, hi = map(int, os.environ['REDUCE_RANGE'].split(':'))
head, lines, tail = lines[:lo - 1], lines[lo - 1:hi], lines[hi:]
_bad = bad
bad = lambda mid: _bad(head + mid + tail)
n = 2
while len(lines) >= 2:
    chunk = max(1, len(lines) // n)
    removed = False
    for i in range(0, len(lines), chunk):
        trial = lines[:i] + lines[i + chunk:]
        if trial and bad(trial):
            lines = trial
            n = max(n - 1, 2)
            removed = True
            open(dst, 'w').writelines(head + lines + tail)
            break
    if not removed:
        if chunk == 1:
            break
        n = min(len(lines), n * 2)
open(dst, 'w').writelines(head + lines + tail)
print(len(head + lines + tail), 'lines')
