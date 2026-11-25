# Profiles from pmu record samples:
#   python3 cc/corpus/prof.py BIN SAMPLES          the hottest functions
#   python3 cc/corpus/prof.py BIN SAMPLES FUNC     FUNC's instructions, with
#                                                  the share of its samples
# BIN is the executable (PIE or not); samples outside it are counted as
# "(elsewhere)", shared libraries and the kernel among them.
import bisect, collections, subprocess, sys

binp, samp = sys.argv[1], sys.argv[2]
syms = []
nm = subprocess.run(['nm', '-n', '--defined-only', binp], capture_output=True, text=True).stdout
for l in nm.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]
# load bias per process: where it mapped the executable's text
bias, raw = {}, []
pie = 'DYN' in subprocess.run(['readelf', '-h', binp], capture_output=True, text=True).stdout
for l in open(samp):
    if l.startswith('mmap '):
        _, pid, a, n, off, path = l.split(None, 5)
        if pie and path.strip().split('/')[-1] == binp.split('/')[-1]:
            bias.setdefault(pid, int(a, 16) - int(off, 16))   # text at its file offset
        continue
    pid, ip = l.split()
    raw.append((pid, int(ip, 16)))
ips = [ip - bias.get(pid, 0 if not pie else 1 << 62) for pid, ip in raw]
end = addrs[-1] + 4096 if addrs else 0
cnt = collections.Counter()
for ip in ips:
    i = bisect.bisect_right(addrs, ip) - 1
    cnt[syms[i][1] if i >= 0 and ip < end else '(elsewhere)'] += 1
tot = max(len(ips), 1)
if len(sys.argv) < 4:
    print('%d samples' % len(ips))
    for name, c in cnt.most_common(25):
        print('%6.2f%%  %s' % (100.0 * c / tot, name))
    sys.exit()
fn = sys.argv[3]
start = [a for a, n in syms if n == fn][0]
k = addrs.index(start)
stop = addrs[k + 1] if k + 1 < len(addrs) else start + 100000
ic = collections.Counter(ip for ip in ips if start <= ip < stop)
ftot = max(sum(ic.values()), 1)
dis = subprocess.run(['objdump', '-d', '--no-show-raw-insn', '--start-address=%#x' % start,
                      '--stop-address=%#x' % stop, binp], capture_output=True, text=True).stdout
print('%s: %d samples (%.1f%%)' % (fn, sum(ic.values()), 100.0 * sum(ic.values()) / tot))
for l in dis.splitlines():
    p = l.split(':', 1)
    try:
        a = int(p[0].strip(), 16)
    except ValueError:
        continue
    c = ic.get(a, 0)
    print(('%5.1f ' % (100.0 * c / ftot) if c else '      ') + l.strip())
