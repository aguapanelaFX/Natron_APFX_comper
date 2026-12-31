"""Pictures for the manual, made from nothing (no footage): plates.py <folder>. Then shots.cpp puts them through the real nodes."""
import sys, os
import numpy as np, cv2, cairocffi as cairo
out = sys.argv[1]; W, H = 1280, 720; rng = np.random.RandomState(7)
def save(name, rgb, a=None):  # linear float rgba, first row at the bottom
    p = np.zeros((H, W, 4), np.float32); p[..., :3] = rgb; p[..., 3] = 1 if a is None else a; p[::-1].tofile(os.path.join(out, name + '.raw'))
def draw(fn, ss=1):
    s = cairo.ImageSurface(cairo.FORMAT_A8, W, H); c = cairo.Context(s); fn(c); s.flush()
    return np.frombuffer(s.get_data(), np.uint8).reshape(H, s.get_stride())[:, :W].astype(np.float32) / 255
def over(bg, col, a): return bg * (1 - a[..., None]) + np.asarray(col, np.float32) * a[..., None]
y, x = np.mgrid[0:H, 0:W].astype(np.float32); u, v = x / W, y / H

# ---- 1. a town at dusk, with its depth
hor = 430; t = np.clip(y / hor, 0, 1)[..., None]
sky = (1 - t) ** 1.2 * np.array([.012, .025, .085]) + t ** 2.2 * np.array([.95, .30, .10]) + t * np.array([.06, .055, .12])
im = sky.astype(np.float32); z = np.full((H, W), 4000., np.float32)
n = cv2.GaussianBlur(rng.rand(H, W).astype(np.float32), (0, 0), 60, sigmaY=9); n = (n - n.min()) / np.ptp(n); im += (np.clip(n - .5, 0, 1) * 1.1 * np.clip(1 - v * 1.4, 0, 1))[..., None] * np.array([.5, .22, .2], np.float32)
for d, col, amp, base, k in [(2200, (.16, .085, .12), 60, 392, 1.7), (1400, (.07, .045, .08), 48, 424, 3.1)]:
    r = base - amp * (np.sin(u[0] * 6.28 * k + d) * .5 + np.sin(u[0] * 6.28 * k * 2.3 + 1) * .3); a = np.clip(y - r, 0, 1); im = over(im, col, a); z = np.where(a > .5, d, z)
lights = np.zeros_like(im)
for d, sc, cnt in [(700, .55, 20), (380, 1., 10), (210, 1.7, 5)]:
    X = -40.
    for i in range(cnt):
        w = rng.uniform(55, 110) * sc; h = rng.uniform(90, 250) * sc; X += w * rng.uniform(.85, 1.25)
        if d < 300 and 380 < X < 900: continue
        x1, x2, y1 = int(X), int(X + w), int(hor + 26 * sc - h); b = np.array([.030, .024, .040]) * (1.8 if d > 600 else 1.)
        m = (x >= x1) & (x < x2) & (y >= y1) & (y < hor + 40 * sc); im[m] = b * (1 + .5 * ((x[m] - x1) / w))[:, None]; z[m] = d
        gx, gy = 13 * sc, 17 * sc
        for a in range(int(w / gx) - 1):
            for q in range(int(h / gy) - 1):
                if rng.rand() < .36:
                    xx, yy = int(x1 + (a + .7) * gx), int(y1 + (q + .8) * gy); c = np.array([[1., .58, .24], [1., .75, .45], [.55, .75, 1.]][rng.choice(3, p=[.6, .3, .1])]) * rng.uniform(.5, 2.4)
                    s = np.s_[max(0, yy):max(0, yy + int(7 * sc)), max(0, xx):max(0, xx + int(6 * sc))]; im[s] = c
road = y > hor + 14; q = np.clip((y - hor - 14) / (H - hor - 14), 0, 1)
z = np.where(road, 120. / np.maximum(q, .03), z); z = np.minimum(z, 4000)
im = np.where(road[..., None], (np.array([.020, .018, .026]) * (1 - .4 * q[..., None])).astype(np.float32), im)
lamp = np.zeros((H, W), np.float32); poles = np.zeros((H, W), np.float32)
for side in (-1, 1):
    for i in range(7):
        d = 150. * 1.45 ** i; s = 150. / d; X = W / 2 + side * (610 * s + 14); g = hor + 14 + (H - hor - 14) * min(1., 120 / d); top = g - 520 * s
        a = draw(lambda c: (c.set_line_width(max(1.2, 9 * s)), c.move_to(X, g), c.line_to(X, top), c.line_to(X - side * 58 * s, top - 6 * s), c.stroke())); im = over(im, (.012, .011, .014), a); z = np.where(a > .4, d, z)
        l = draw(lambda c: (c.arc(X - side * 62 * s, top + 2 * s, max(1.6, 13 * s), 0, 7), c.fill())); im = over(im, np.array([1., .62, .26]) * 26, l); z = np.where(l > .3, d, z)
ref = im[::-1][:H]; k = hor + 14; mir = np.zeros_like(im); mir[k:] = im[:k][::-1][:H - k]; mir = cv2.GaussianBlur(mir, (0, 0), 3, sigmaY=26); wob = (.55 + .9 * cv2.GaussianBlur(rng.rand(H, W).astype(np.float32), (0, 0), 14, sigmaY=2)); wob = (wob - .75) * 3; mir2 = mir * np.clip(wob, .1, 1.4)[..., None]
im = im + mir2 * .30 * road[..., None]
save('town', im); save('town_depth', np.repeat(z[..., None], 3, 2))

# ---- 2. somebody in front of a green screen
def person(c, part):
    cx = 610
    if part == 'body': c.move_to(cx - 330, 720); c.curve_to(cx - 300, 560, cx - 210, 520, cx - 90, 492); c.line_to(cx - 78, 420); c.line_to(cx + 78, 420); c.line_to(cx + 90, 492); c.curve_to(cx + 210, 520, cx + 300, 560, cx + 330, 720); c.close_path(); c.fill()
    if part == 'neck': c.move_to(cx - 72, 512); c.line_to(cx - 62, 400); c.line_to(cx + 62, 400); c.line_to(cx + 72, 512); c.curve_to(cx + 30, 552, cx - 30, 552, cx - 72, 512); c.fill()
    if part == 'head': c.save(); c.translate(cx, 312); c.scale(108, 142); c.arc(0, 0, 1, 0, 7); c.restore(); c.fill()
    if part == 'hair': c.move_to(cx - 118, 372); c.curve_to(cx - 170, 180, cx - 96, 128, cx, 126); c.curve_to(cx + 100, 126, cx + 172, 186, cx + 120, 372); c.curve_to(cx + 116, 270, cx + 84, 226, cx + 30, 222); c.curve_to(cx - 40, 218, cx - 104, 262, cx - 118, 372); c.fill()
    if part == 'strands':
        r = np.random.RandomState(3)
        for i in range(420):
            a = r.uniform(-3.5, .36); L = r.uniform(16, 78); X = cx + 132 * np.cos(a); Y = 262 + 128 * np.sin(a) if a < 0 else 262 + 200 * np.sin(a); b = a + r.uniform(-.8, .8)
            c.set_line_width(r.uniform(.5, 1.5)); c.move_to(X - 16 * np.cos(a), Y - 16 * np.sin(a)); c.curve_to(X + L * .4 * np.cos(a), Y + L * .4 * np.sin(a), X + L * .8 * np.cos(b), Y + L * .7 * np.sin(b), X + L * np.cos(b), Y + L * np.sin(b) + 8); c.stroke()
P = {k: draw(lambda c: person(c, k)) for k in ('body', 'neck', 'head', 'hair', 'strands')}
shade = np.clip(.45 + .75 * (x - 400) / 420, .18, 1.25)[..., None]; fg = np.zeros((H, W, 3), np.float32); al = np.zeros((H, W), np.float32)
def put(col, a):
    global fg, al
    fg = fg * (1 - a[..., None]) + np.asarray(col, np.float32) * shade * a[..., None]; al = al + a - al * a
put((.10, .045, .025), P['strands'] * .8); put((.16, .20, .30), P['body']); put((.44, .25, .175), P['neck']); put((.62, .37, .27), P['head']); put((.085, .04, .022), P['hair'])
fg *= 1 + .05 * cv2.GaussianBlur(rng.randn(H, W).astype(np.float32), (0, 0), 1.2)[..., None] * 3
fold = np.sin((x * .035 + y * .012)) * .10 * P['body']; fg *= (1 + fold)[..., None]
al2 = cv2.GaussianBlur(al, (0, 0), .8); fg = cv2.GaussianBlur(fg, (0, 0), .8)
scr = np.array([.045, .34, .075], np.float32) * (1.12 - .85 * ((u - .42) ** 2 + (v - .4) ** 2))[..., None]
spill = np.array([.0, .035, .004], np.float32) * al2[..., None] * (.4 + 1.6 * np.clip(1 - cv2.GaussianBlur(al, (0, 0), 30), 0, 1))[..., None]
g = fg + spill + scr * (1 - al2[..., None]); g += rng.randn(H, W, 3).astype(np.float32) * .003; save('green', np.maximum(g, 0)); save('green_true', np.repeat(al2[..., None], 3, 2))

# ---- 3. a wall with something that has to go
bw, bh = 104, 46; row = np.floor(y / bh); X = x + (row % 2) * bw / 2; col = np.floor(X / bw); fx, fy = X % bw, y % bh
rnd = rng.rand(64, 64); tone = rnd[(row.astype(int)) % 64, (col.astype(int)) % 64]; mort = np.clip(np.minimum(np.minimum(fx, bw - fx), np.minimum(fy, bh - fy)) / 3.2 - .6, 0, 1); mort = cv2.GaussianBlur(mort, (0, 0), .8)
tx = cv2.GaussianBlur(rng.randn(H, W).astype(np.float32), (0, 0), 1.3) * 1.4 + cv2.GaussianBlur(rng.randn(H, W).astype(np.float32), (0, 0), 9) * 7
brick = (np.array([.27, .095, .055]) * (.65 + .7 * tone)[..., None] * (1 + .16 * tx)[..., None]); wall = np.array([.21, .185, .16]) * (1 - mort[..., None]) * (1 + .06 * tx)[..., None] + brick * mort[..., None]
wall = (wall * (1.35 - .9 * u)[..., None]).astype(np.float32); clean = wall.copy()
sign = draw(lambda c: (c.rectangle(520, 250, 240, 190), c.fill())); sh = np.roll(cv2.GaussianBlur(sign, (0, 0), 9), (14, 10), (0, 1)); wall *= (1 - .55 * sh)[..., None]; wall = over(wall, (.62, .60, .55), sign)
txt = np.zeros((H, W), np.uint8); cv2.putText(txt, 'EXIT', (545, 372), cv2.FONT_HERSHEY_DUPLEX, 2.6, 255, 9, cv2.LINE_AA); wall = over(wall, (.45, .03, .02), txt.astype(np.float32) / 255)
wire = draw(lambda c: (c.set_line_width(5), c.move_to(0, 120), c.curve_to(400, 230, 800, 90, 1280, 190), c.stroke())); wall = over(wall, (.012, .012, .014), wire)
m = draw(lambda c: (c.rectangle(508, 238, 286, 238), c.fill(), c.set_line_width(13), c.move_to(-5, 120), c.curve_to(400, 230, 800, 90, 1285, 190), c.stroke())); save('wall', np.maximum(wall, 0)); save('wall_matte', np.repeat(m[..., None], 3, 2), m)
