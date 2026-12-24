# Minimal minidump reader: exception, faulting module+offset, and game return addresses
# on the stack. Usage: python -I tools/minidump.py <file.dmp> [client.log]
import datetime, re, sys, struct
d = open(sys.argv[1], 'rb').read()
assert d[:4] == b'MDMP'
n, dirrva = struct.unpack_from('<II', d, 8)
streams = {}
for i in range(n):
    t, size, rva = struct.unpack_from('<III', d, dirrva + 12 * i)
    streams[t] = (size, rva)
BS = chr(92)
timestamp = struct.unpack_from('<I', d, 20)[0]
utc = datetime.datetime.fromtimestamp(timestamp, datetime.timezone.utc)
print("dump UTC", utc.isoformat())
# MINIDUMP_MISC_INFO_3 carries the source PC's bias, independent of our timezone.
if 15 in streams:
    size, pos = streams[15]
    if size >= 12:
        flags, pid = struct.unpack_from('<II', d, pos + 4)
        if flags & 1:
            print("PID", pid)
        if size >= 24 and flags & 2:
            created = struct.unpack_from('<I', d, pos + 12)[0]
            if 0 < created <= timestamp:
                print("process age (s)", timestamp - created)
        if size >= 232 and flags & 0x40:
            zone, bias = struct.unpack_from('<Ii', d, pos + 56)
            if zone in (1, 2):
                bias += struct.unpack_from('<i', d, pos + (144 if zone == 1 else 228))[0]
            if zone in (0, 1, 2) and abs(bias) < 1440:
                tz = datetime.timezone(datetime.timedelta(minutes=-bias))
                print("dump local", utc.astimezone(tz).isoformat())
mods = []
game_base = None
size, rva = streams[4]
cnt = struct.unpack_from('<I', d, rva)[0]
for i in range(cnt):
    o = rva + 4 + 108 * i
    base, sz = struct.unpack_from('<QI', d, o)
    namerva = struct.unpack_from('<I', d, o + 20)[0]
    ln = struct.unpack_from('<I', d, namerva)[0]
    name = d[namerva + 4:namerva + 4 + ln].decode('utf-16le')
    mods.append((base, sz, name.split(BS)[-1]))
    module = mods[-1][2].lower()
    if module in ("tlou-ii.exe", "tlou-ii-l.exe"):
        game_base = base
    if i == 0:
        print("process image", mods[-1][2])
    if module in ("pspcsdkui.exe", "coremessagingxp.dll"):
        ms, ls = struct.unpack_from('<II', d, o + 32)
        print(module, "version", f"{ms >> 16}.{ms & 65535}.{ls >> 16}.{ls & 65535}")
    if module in ("tlou-ii.exe", "tlou-ii-l.exe") or module.startswith("coop"):
        stamp = struct.unpack_from('<I', d, o + 16)[0]
        print(f"{module} base={base:#x} image={sz:#x} PE={stamp:#010x}")
if len(sys.argv) > 2:
    log = open(sys.argv[2], encoding="utf-8", errors="replace").read()
    entries = re.findall(r'bridge: \[player\] root=([0-9a-f]+) \(\+0x([0-9a-f]+)\)', log, re.I)
    bases = {int(root, 16) - int(offset, 16) for root, offset in entries}
    if not bases or game_base is None:
        print("session check: insufficient data")
    elif game_base not in bases:
        print("session check: MISMATCH, game base in log:", ", ".join(map(hex, sorted(bases))))
    else:
        print("session check: compatible base, verify DLL and time separately")
def where(a):
    for b, s, nm in mods:
        if b <= a < b + s: return f"{nm}+{a - b:#x}"
    return hex(a)
size, rva = streams[6]
tid = struct.unpack_from('<I', d, rva)[0]
code, flags, rec, addr, np_ = struct.unpack_from('<IIQQI', d, rva + 8)
params = struct.unpack_from('<15Q', d, rva + 8 + 32)
print("thread", tid, "code", hex(code), "at", where(addr), "params", [hex(p) for p in params[:np_]])
ctxsize, ctxrva = struct.unpack_from("<II", d, rva + 8 + 152)
rsp = struct.unpack_from('<Q', d, ctxrva + 0x98)[0]
rip = struct.unpack_from('<Q', d, ctxrva + 0xF8)[0]
print("rip", where(rip), "rsp", hex(rsp))
def readmem(addr, ln):
    if 9 in streams:
        size, rva = streams[9]
        cnt, base = struct.unpack_from('<QQ', d, rva)
        cur = base
        for i in range(cnt):
            st, sz = struct.unpack_from('<QQ', d, rva + 16 + 16 * i)
            if st <= addr < st + sz: return d[cur + (addr - st):cur + (addr - st) + ln]
            cur += sz
    if 5 in streams:
        size, rva = streams[5]
        cnt = struct.unpack_from('<I', d, rva)[0]
        for i in range(cnt):
            st, sz, r = struct.unpack_from('<QII', d, rva + 4 + 16 * i)
            if st <= addr < st + sz: return d[r + (addr - st):r + (addr - st) + ln]
    return b''
stk = readmem(rsp, 0x2000)
hits = []
for i in range(0, len(stk) - 8, 8):
    v = struct.unpack_from('<Q', stk, i)[0]
    w = where(v)
    if ('tlou-ii' in w or 'coop' in w) and len(hits) < 30: hits.append(w)
print("possible stack addresses (not unwound):", hits)
