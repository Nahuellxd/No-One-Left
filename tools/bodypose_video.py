"""Draws what tests/bodypose_test writes with a file name: both bodies, from the side and from the front.
  bodypose_test joints.txt; python3 bodypose_video.py joints.txt out.mp4 | sheet.png [from s] [to s]"""
import math, subprocess, sys
from PIL import Image, ImageDraw
J = "pelvis spinea spineb spinec spined neck heada headb cl sl el wl fl tl hl kl al bl cr sr er wr fr tr hr kr ar br".split()
I = {n: i for i, n in enumerate(J)}
LIMBS = [("hl", "kl", .085, .06), ("kl", "al", .06, .042), ("al", "bl", .045, .035), ("sl", "el", .05, .04), ("el", "wl", .04, .03), ("wl", "fl", .04, .03),
         ("hr", "kr", .085, .06), ("kr", "ar", .06, .042), ("ar", "br", .045, .035), ("sr", "er", .05, .04), ("er", "wr", .04, .03), ("wr", "fr", .04, .03),
         ("pelvis", "spineb", .13, .12), ("spineb", "spined", .12, .13), ("sl", "sr", .06, .06), ("hl", "hr", .09, .09), ("neck", "headb", .05, .06)]
rows = [[float(v) for v in l.split()] for l in open(sys.argv[1])]
A, B = rows[0::2], rows[1::2]
PL = (1.45, 0, .55); yaw = math.radians(-135.8)   # where the second one stands, looking so that the partner is 25 degrees to its left


def body(r, second):
    p = [r[3 * i:3 * i + 3] for i in range(len(J))]
    if second:
        c, s = math.cos(yaw), math.sin(yaw)
        p = [(x * c + z * s + PL[0], y, -x * s + z * c + PL[2]) for x, y, z in p]
    return p


def view(d, box, bodies, ang, scale):
    x0, y0, w, h = box
    c, s = math.cos(ang), math.sin(ang)
    def pr(p):
        x, y, z = p[0] - .5, p[1], p[2] - .15
        u, dep = x * c - z * s, x * s + z * c
        k = 1 / (1 + (dep + 3.5) * .06) * 1.2
        return x0 + w / 2 + u * scale * k, y0 + h * .84 - (y - dep * -.18) * scale * k, dep, scale * k
    for g in range(-6, 7):
        for a, b in (((g * .5, 0, -3), (g * .5, 0, 3)), ((-3, 0, g * .5), (3, 0, g * .5))):
            d.line([pr(a)[:2], pr(b)[:2]], fill=(58, 62, 70), width=1)
    parts = []
    for who, p in enumerate(bodies):
        base = (205, 120, 95) if who == 0 else (95, 150, 205)
        for a, b, ra, rb in LIMBS:
            P, Q2 = p[I[a]], p[I[b]]
            right = a[-1] == "r" and len(a) == 2
            parts.append((max(pr(P)[2], pr(Q2)[2]) + .5 * (min(pr(P)[2], pr(Q2)[2]) - max(pr(P)[2], pr(Q2)[2])), P, Q2, ra, rb, tuple(int(v * (.72 if right else 1)) for v in base)))
        hd = p[I["headb"]]; nk = p[I["neck"]]; f = [hd[k] + (hd[k] - nk[k]) * .45 for k in range(3)]
        parts.append((pr(f)[2], f, f, .105, .105, tuple(min(255, int(v * 1.12)) for v in base)))
    for _, P, Q2, ra, rb, col in sorted(parts, key=lambda t: -t[0]):
        a, b = pr(P), pr(Q2)
        N = max(1, int(math.hypot(a[0] - b[0], a[1] - b[1]) / 3))
        for e, cc in ((2, (24, 26, 30)), (0, col)):
            for k in range(N + 1):
                t = k / N; x = a[0] + (b[0] - a[0]) * t; y = a[1] + (b[1] - a[1]) * t; r = (ra + (rb - ra) * t) * a[3] + e
                d.ellipse((x - r, y - r, x + r, y + r), fill=cc)


def frame(i, w, h, note=""):
    im = Image.new("RGB", (w, h), (36, 39, 45)); d = ImageDraw.Draw(im)
    bodies = [body(A[i], False), body(B[i], True)]
    if i / 60 < 8.2: bodies = bodies[:1]
    view(d, (0, 0, w // 2, h), bodies, math.radians(90), h * .42); view(d, (w // 2, 0, w // 2, h), bodies, math.radians(20), h * .42)
    d.text((8, 6), f"{i / 60:.2f} s {note}", fill=(230, 230, 230)); return im


if __name__ == "__main__":
    out = sys.argv[2]; t0 = float(sys.argv[3]) if len(sys.argv) > 3 else 0; t1 = float(sys.argv[4]) if len(sys.argv) > 4 else len(A) / 60 - .1
    if out.endswith(".png"):
        n = 12; W, H = 640, 300; sheet = Image.new("RGB", (W * 3, H * 4))
        for k in range(n): sheet.paste(frame(int((t0 + (t1 - t0) * k / (n - 1)) * 60), W, H), (k % 3 * W, k // 3 * H))
        sheet.save(out)
    else:
        W, H = 1280, 600
        ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", "30", "-i", "-", "-pix_fmt", "yuv420p", "-crf", "20", out], stdin=subprocess.PIPE)
        for i in range(int(t0 * 60), int(t1 * 60), 2): ff.stdin.write(frame(i, W, H).tobytes())
        ff.stdin.close(); ff.wait()
