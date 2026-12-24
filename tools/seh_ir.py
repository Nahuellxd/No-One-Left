"""Make __try catch bad accesses in its own body when the mod is built with clang for MinGW.

usage: seh_ir.py normal.ll async.ll out.ll

clang only does that with -fasync-exceptions, and on MinGW that flag breaks the clean-up code of ordinary C++
functions. So both files come from the same source, without and with the flag, and out.ll is the normal one with
only the __try functions (personality __C_specific_handler) taken from the other. Anything unexpected stops it.
"""
import re, sys

FUNC = re.compile(r"^define [^\n]*\n.*?^\}$", re.M | re.S)
NAME = re.compile(r'@("[^"]+"|[-\w$.]+)')
def name(body): return NAME.search(body.split("\n", 1)[0]).group(1)
def seh(body): return "@__C_specific_handler" in body.split("\n", 1)[0]
def globals_(text): return {m.group(1): m.group(2) for m in re.finditer(r'^@("[^"]+"|[-\w$.]+) = ([^\n]*)$', text, re.M)}
def groups(text): return {m.group(1): m.group(2) for m in re.finditer(r"^attributes #(\d+) = ([^\n]*)$", text, re.M)}
def plain(line): return re.sub(r"(, )?![\w.]+ !\d+|#\d+", "", line)

normal, other = (open(p, encoding="utf-8").read() for p in sys.argv[1:3])
donors = {name(b): b for b in FUNC.findall(other) if seh(b)}
have = {name(b) for b in FUNC.findall(normal)}
# A __try whose body makes no call has no handler at all in the normal build, so only the other one names them all.
if not {name(b) for b in FUNC.findall(normal) if seh(b)} <= set(donors) <= have: sys.exit("seh_ir: the two builds have different __try functions")
ng, og, oa = globals_(normal), globals_(other), groups(other)
known = set(ng) | {name(b) for b in FUNC.findall(normal)} | {NAME.search(l).group(1) for l in re.findall(r"^declare [^\n]*$", normal, re.M)}
declared = {NAME.search(l).group(1): l for l in re.findall(r"^declare [^\n]*$", other, re.M)}
BASE, used, extra = 1000000, set(), {}
def take(m):
    body = m.group(0)
    if name(body) not in donors: return body
    body = donors[name(body)]
    if "<badref>" in body: sys.exit("seh_ir: broken code in " + name(body))
    body = re.sub(r",? !(?!\")[\w.]+ !\d+", "", body)                      # hints only (tbaa, loop)
    for n in set(NAME.findall(body)):
        if n in og and plain(og[n]) != plain(ng.get(n, "")): sys.exit(f"seh_ir: @{n} differs between the two builds")
        if n not in known:
            if n not in declared: sys.exit(f"seh_ir: @{n} is missing from the normal build")
            extra[n] = declared[n]
    def group(g): used.add(g.group(1)); return f"#{BASE + int(g.group(1))}"
    return re.sub(r"(?<=[ )])#(\d+)", group, body)
out = FUNC.sub(take, normal)
for n in sorted(extra):
    out += "\n" + re.sub(r"#(\d+)", lambda g: (used.add(g.group(1)), f"#{BASE + int(g.group(1))}")[1], extra[n])
out += "".join(f"\nattributes #{BASE + int(g)} = {oa[g]}" for g in sorted(used, key=int)) + "\n"
# The code generator writes the wider handler ranges only with this module flag.
flags = re.search(r"^!llvm\.module\.flags = !\{([^}\n]*)\}$", out, re.M)
if '!"eh-asynch"' in out or not flags: sys.exit("seh_ir: unexpected module flags")
if donors: out = out.replace(flags.group(0), f"!llvm.module.flags = !{{{flags.group(1)}, !{BASE}}}") + f'!{BASE} = !{{i32 1, !"eh-asynch", i32 1}}\n'
open(sys.argv[3], "w", encoding="utf-8").write(out)
print(f"seh_ir: {len(donors)} __try functions")
