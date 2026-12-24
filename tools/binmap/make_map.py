#!/usr/bin/env python3
"""Relocate the mod's fixed rvas from one build of tlou-ii.exe to another.

The mod was written against the April 2025 exe (PE timestamp 67ED75F7). A patch moves code and data by a few
KB. This compares the two exes and writes src/mod/build_map_<timestamp>.h: for every rva the mod uses, where it is
in the new exe. Needs Python 3 and binutils' objdump on PATH (Linux, WSL or MSYS2). No other packages.

    python make_map.py OLD.exe NEW.exe [--used used_rvas.txt] [--out ../../src/mod/build_map_687DF976.h]

How it works
  * the .pdata table of each exe lists every function (start, end);
  * each function's bytes are normalised: the 32-bit fields that change when code moves (call/jmp/jcc targets
    and rip-relative displacements) are zeroed, using objdump to find instruction boundaries;
  * a function whose normalised bytes are identical (and unique) in both exes is the same function: that is
    98 % of them. Those pairs are anchors. A repeated body is told apart by how far its neighbours moved.
  * a function without a match is compared with the candidates in the window its neighbours' shifts allow,
    and kept only with a clear margin; leaf functions with no .pdata entry are matched by their first bytes;
  * data addresses come from the instructions that reference them: in two matched functions the k-th rip-relative
    reference points at the old datum in one and the new datum in the other; the majority wins.
Everything is read-only; the exes are only read.
"""
import argparse, bisect, collections, difflib, hashlib, re, struct, subprocess, sys, tempfile, os

TEXT_VA = 0x1000


class PE:
    def __init__(self, path):
        self.path = path
        self.f = open(path, 'rb')
        b = self.f.read(4096)
        o = struct.unpack_from('<I', b, 0x3C)[0]
        _, _, nsec, ts, _, _, optsz, _ = struct.unpack_from('<4sHHIIIHH', b, o)
        self.ts = ts
        opt = o + 24
        self.secs = []
        for i in range(nsec):
            name, vs, va, rs, ro = struct.unpack_from('<8sIIII', b, opt + optsz + 40 * i)
            self.secs.append((name.rstrip(b'\0').decode(), va, vs, ro, rs))
        ex_rva, ex_size = struct.unpack_from('<II', b, opt + 112 + 3 * 8)
        pd = self.read_rva(ex_rva, ex_size)
        self.funcs = sorted(struct.unpack_from('<III', pd, 12 * i)[:2] for i in range(ex_size // 12))
        self.starts = [s for s, e in self.funcs]
        name, va, vs, ro, rs = self.secs[0]
        assert name == '.text' and va == TEXT_VA, 'unexpected first section'
        self.f.seek(ro)
        self.text = self.f.read(vs)
        self.data_va = self.secs[1][1]      # .rdata and everything after it is "data"

    def read_rva(self, rva, n):
        for name, va, vs, ro, rs in self.secs:
            if va <= rva < va + max(vs, rs):
                self.f.seek(ro + rva - va)
                return self.f.read(n)
        return b''

    def is_start(self, rva):
        i = bisect.bisect_left(self.starts, rva)
        return i < len(self.starts) and self.starts[i] == rva


LINE = re.compile(r'^\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*(?:\t(.*))?$')
RIP = re.compile(r'(-?0x[0-9a-f]+)\(%rip\)')
CMT = re.compile(r'#\s*0x([0-9a-f]+)')


def normalise(pe):
    """-> (normalised .text bytes, [(instruction rva, rip-relative target rva)])"""
    norm = bytearray(pe.text)
    refs = []
    with tempfile.NamedTemporaryFile(delete=False) as tmp:
        tmp.write(pe.text)
    try:
        p = subprocess.Popen(['objdump', '-D', '-b', 'binary', '-m', 'i386:x86-64', tmp.name],
                             stdout=subprocess.PIPE, text=True, bufsize=1 << 20)
        cur = None

        def flush(c):
            if c is None:
                return
            off, bs, tx = c
            if tx and '(%rip)' in tx:
                m = RIP.search(tx)
                if m:
                    pat = (int(m.group(1), 16) & 0xFFFFFFFF).to_bytes(4, 'little')
                    i = bytes(bs).find(pat)
                    if i >= 0:
                        for k in range(4):
                            norm[off + i + k] = 0
                c2 = CMT.search(tx)
                if c2:
                    refs.append((off + TEXT_VA, int(c2.group(1), 16) + TEXT_VA))
            if len(bs) >= 5 and bs[0] in (0xE8, 0xE9):
                for k in range(1, 5):
                    norm[off + k] = 0
            elif len(bs) >= 6 and bs[0] == 0x0F and 0x80 <= bs[1] <= 0x8F:
                for k in range(2, 6):
                    norm[off + k] = 0

        for line in p.stdout:
            m = LINE.match(line.rstrip('\n'))
            if not m:
                continue
            off = int(m.group(1), 16)
            raw = bytes.fromhex(m.group(2).replace(' ', ''))
            tx = m.group(3)
            if tx is None and cur is not None and off == cur[0] + len(cur[1]):
                cur[1] += raw
                continue
            flush(cur)
            cur = [off, bytearray(raw), tx]
        flush(cur)
        p.wait()
    finally:
        os.unlink(tmp.name)
    return bytes(norm), refs


def func_hashes(pe, norm):
    out = []
    for b, e in pe.funcs:
        if b >= TEXT_VA and e - TEXT_VA <= len(norm):
            out.append((b, e, hashlib.sha1(norm[b - TEXT_VA:e - TEXT_VA]).digest()))
    return out


def lis(pairs):
    """longest run of (old, new) pairs increasing in both"""
    pairs = sorted(pairs)
    tails, idx, prev = [], [], [-1] * len(pairs)
    for i, (o, n) in enumerate(pairs):
        k = bisect.bisect_left(tails, n)
        if k == len(tails):
            tails.append(n); idx.append(i)
        else:
            tails[k] = n; idx[k] = i
        prev[i] = idx[k - 1] if k > 0 else -1
    seq, i = [], idx[-1]
    while i != -1:
        seq.append(pairs[i]); i = prev[i]
    return seq[::-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('old'); ap.add_argument('new')
    ap.add_argument('--used', help='file with the old rvas to map (hex, whitespace separated)')
    ap.add_argument('--out')
    a = ap.parse_args()
    old, new = PE(a.old), PE(a.new)
    print('old %08X (%d functions)   new %08X (%d functions)' % (old.ts, len(old.funcs), new.ts, len(new.funcs)))
    onorm, orefs = normalise(old)
    nnorm, nrefs = normalise(new)
    of, nf = func_hashes(old, onorm), func_hashes(new, nnorm)
    oc, nc = collections.Counter(h for _, _, h in of), collections.Counter(h for _, _, h in nf)
    nby = collections.defaultdict(list)
    for b, e, h in nf:
        nby[h].append(b)
    uniq = [(b, nby[h][0]) for b, e, h in of if oc[h] == 1 and nc[h] == 1]
    seq = lis(uniq)
    print('exact unique matches %d, consistent %d' % (len(uniq), len(seq)))
    ao = [o for o, n in seq]

    def bracket(o):
        k = bisect.bisect_right(ao, o)
        lo = seq[k - 1][1] - seq[k - 1][0] if k > 0 else None
        hi = seq[k][1] - seq[k][0] if k < len(seq) else None
        lo = hi if lo is None else lo
        hi = lo if hi is None else hi
        return min(lo, hi), max(lo, hi)

    ohash = {b: h for b, e, h in of}
    osize = {b: e - b for b, e, h in of}
    nsize = {b: e - b for b, e, h in nf}
    nstart = [b for b, e, h in nf]

    used = []
    if a.used:
        used = sorted({int(x, 16) for x in open(a.used).read().split()})
    result = {}     # old rva -> (new rva, how)
    for t in used:
        if t >= old.data_va:
            continue
        if old.is_start(t) and t in osize:
            c = nby.get(ohash[t], [])
            lo, hi = bracket(t)
            if len(c) == 1:
                result[t] = (c[0], 'exact')
            elif len(c) > 1:
                ok = [x for x in c if lo - 0x20 <= x - t <= hi + 0x20]
                if len(ok) == 1:
                    result[t] = (ok[0], 'exact by shift')
            else:
                body = onorm[t - TEXT_VA:t - TEXT_VA + min(osize[t], 600)]
                sc = []
                for s in nstart:
                    if t + lo - 0x400 <= s <= t + hi + 0x400:
                        sc.append((difflib.SequenceMatcher(None, body, nnorm[s - TEXT_VA:s - TEXT_VA + min(nsize[s], 600)], autojunk=False).ratio(), s))
                sc.sort(reverse=True)
                if sc and sc[0][0] >= 0.9 and (len(sc) < 2 or sc[0][0] - sc[1][0] >= 0.05):
                    result[t] = (sc[0][1], 'similar %.2f' % sc[0][0])
        else:   # leaf function without a .pdata entry: first bytes up to the padding
            body = bytearray()
            for k in range(600):          # up to the int3 padding that ends the function
                b = onorm[t - TEXT_VA + k]
                if b == 0xCC and k >= 8:
                    break
                body.append(b)
            lo, hi = bracket(t)
            hits = [s for s in range((t + lo - 0x200) & ~0xF, t + hi + 0x200, 0x10)
                    if len(body) >= 8 and nnorm[s - TEXT_VA:s - TEXT_VA + len(body)] == bytes(body)]
            if len(hits) > 1:             # same body twice: the one at a shift its neighbours also show
                near = [h for h in hits if (h - t) in (lo, hi)]
                if len(near) == 1:
                    hits = near
            if len(hits) == 1:
                result[t] = (hits[0], 'leaf')

    # data: vote on the targets of matched functions' rip-relative references
    def by_func(funcs, refs):
        starts = [b for b, e, h in funcs]
        d = collections.defaultdict(list)
        for ins, tg in refs:
            i = bisect.bisect_right(starts, ins) - 1
            if i >= 0 and funcs[i][0] <= ins < funcs[i][1]:
                d[funcs[i][0]].append(tg)
        return d
    od, nd = by_func(of, orefs), by_func(nf, nrefs)
    votes = collections.defaultdict(collections.Counter)
    for o, n in seq:
        x, y = od.get(o, []), nd.get(n, [])
        if len(x) == len(y):
            for ta, tb in zip(x, y):
                if ta >= old.data_va:
                    votes[ta][tb] += 1
    keys = sorted(votes)
    for t in used:
        if t < old.data_va:
            continue
        if t in votes:
            (best, v), *rest = votes[t].most_common(2) + [(None, 0)]
            if v >= 2 and rest[0][1] == 0:
                result[t] = (best, 'data, %d votes' % v)
        else:   # no direct reference: the nearest referenced neighbours must agree on the shift
            k = bisect.bisect_left(keys, t)
            if 0 < k < len(keys):
                lo, hi = keys[k - 1], keys[k]
                dl, dh = votes[lo].most_common(1)[0][0] - lo, votes[hi].most_common(1)[0][0] - hi
                if dl == dh and hi - lo < 0x2000:
                    result[t] = (t + dl, 'data, neighbours')

    miss = [t for t in used if t not in result]
    print('mapped %d of %d rvas; not mapped: %s' % (len(result), len(used), ' '.join('0x%X' % t for t in miss)))
    kinds = collections.Counter(v[1].split(' ')[0].rstrip(',') for v in result.values())
    print(dict(kinds))
    if a.out:
        with open(a.out, 'w') as f:
            f.write('// Generated by tools/binmap/make_map.py: tlou-ii.exe %08X -> %08X. Do not edit.\n' % (old.ts, new.ts))
            f.write('// Each entry: rva in the old exe, rva in the new one (how it was matched).\n#pragma once\n#include <cstdint>\n\n')
            f.write('namespace coop {\nconstexpr uint32_t kBuildMapFrom = 0x%08X;\nconstexpr uint32_t kBuildMapTo = 0x%08X;\n' % (old.ts, new.ts))
            f.write('struct BuildMapEntry { uint32_t oldRva, newRva; };\nconstexpr BuildMapEntry kBuildMap[] = {\n')
            for t in sorted(result):
                f.write('    {0x%X, 0x%X},   // %s\n' % (t, result[t][0], result[t][1]))
            f.write('};\n}  // namespace coop\n')
        print('wrote', a.out)


if __name__ == '__main__':
    main()
