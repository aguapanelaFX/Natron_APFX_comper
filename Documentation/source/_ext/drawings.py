"""Drawings of the SOLVFX manual, as svg. Colours: the ones of the application."""
import math, random
O, Y, C, T, D, L = '#e0743a', '#ffd257', '#ede6df', '#cfc8c1', '#978f87', '#4b433d'
BLUE, GREEN, RED = '#7cb8e8', '#62b862', '#e0564a'


def svg(w, h, body, label): return '<svg viewBox="0 0 %d %d" width="%d" fill="none" role="img" aria-label="%s">%s</svg>' % (w, h, w, label, body)
def t(x, y, s, c=T, z=14, a='start', w=400): return '<text x="%.1f" y="%.1f" font-size="%s" fill="%s" text-anchor="%s" font-weight="%d">%s</text>' % (x, y, z, c, a, w, s)
def r(x, y, w, h, f='none', s='none', rx=3, sw=1.2, e=''): return '<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" rx="%s" fill="%s" stroke="%s" stroke-width="%s" %s/>' % (x, y, w, h, rx, f, s, sw, e)
def p(d, s=T, w=1.6, f='none', e=''): return '<path d="%s" stroke="%s" stroke-width="%s" fill="%s" stroke-linejoin="round" stroke-linecap="round" %s/>' % (d, s, w, f, e)
def c(x, y, q, f='none', s='none', w=1.5): return '<circle cx="%.1f" cy="%.1f" r="%.1f" fill="%s" stroke="%s" stroke-width="%s"/>' % (x, y, q, f, s, w)
def arrow(x1, y1, x2, y2, s=T, w=1.8, dash=''):
    l = math.hypot(x2 - x1, y2 - y1); a, b = (x2 - x1) / l, (y2 - y1) / l
    return p('M%.1f %.1fL%.1f %.1f' % (x1, y1, x2 - a * 8, y2 - b * 8), s, w, e='stroke-dasharray="%s"' % dash if dash else '') + p('M%.1f %.1fL%.1f %.1fL%.1f %.1fz' % (x2, y2, x2 - a * 10 - b * 4.5, y2 - b * 10 + a * 4.5, x2 - a * 10 + b * 4.5, y2 - b * 10 - a * 4.5), 'none', 0, s)
def poly(q, s=T, w=1.6, f='none', e=''): return p('M' + 'L'.join('%.1f %.1f' % z for z in q) + 'z', s, w, f, e)
def cam(x, y, d=1, s=C): return r(x - 15, y - 10, 30, 20, '#35302c', s) + poly([(x + d * 15, y - 4), (x + d * 27, y - 11), (x + d * 27, y + 11), (x + d * 15, y + 4)], s, 1.4, '#35302c')


def interface():
    o = r(0, 0, 760, 430, '#161413', L, 6) + ''.join(t(16 + i * 58, 21, s, D, 13) for i, s in enumerate(['File', 'Edit', 'Layout', 'Display', 'Render', 'Cache', 'Help']))
    o += r(8, 34, 34, 388, '#1f1c1a') + ''.join(r(15, 44 + i * 30, 20, 20, x, rx=3) for i, x in enumerate(['#bcbcbc', '#8bd98b', '#c9bea3', '#ac5683', '#9cb5e6', '#f2ad74', '#3fe35c', '#6c80d8', '#d3a9ea', '#6f9c4e', '#7fa9b5']))
    o += r(48, 34, 398, 388, '#1f1c1a') + r(48, 34, 398, 26, '#282421') + t(60, 52, 'Viewer1', C, 13, w=600) + t(130, 52, 'rgba', D, 13) + t(180, 52, 'sRGB', D, 13) + t(388, 52, '3D', D, 13)
    o += r(62, 72, 370, 208, '#24304a', rx=0) + p('M62 235L130 190L176 214L250 150L318 216L370 186L432 226L432 280L62 280z', 'none', 0, '#6b4a4c') + c(352, 116, 16, '#f2ad74') + r(62, 232, 370, 48, '#241d24', rx=0)
    o += r(62, 292, 370, 24, '#282421') + t(74, 309, 'f/8   gamma 1   saturation 1', D, 12.5) + r(62, 330, 370, 20, '#161413') + r(62, 344, 210, 4, GREEN, rx=0) + p('M196 326L196 352', Y, 2.5) + p('M92 330L92 350M392 330L392 350', O, 2) + t(247, 384, '1050', C, 15, 'middle', 600) + ''.join(p(d, T, 1.2, T) for d in ['M176 372L164 379L176 386z', 'M318 372L330 379L318 386z'])
    o += r(452, 34, 300, 388, '#1f1c1a') + r(452, 34, 300, 26, '#282421') + t(464, 52, 'Node Graph', C, 13, w=600) + t(546, 52, 'Curve Editor', D, 13) + t(632, 52, 'Dope Sheet', D, 13)
    def n(x, y, s, a, sel=0, rx=3, tc='#171310'): return (r(x - 45, y - 13, 90, 26, 'none', Y, 5, 2.2) if sel else '') + r(x - 42, y - 10, 84, 20, a, rx=rx) + t(x, y + 4.4, s, tc, 12.5, 'middle', 600)
    o += p('M530 100L530 214M650 100L650 160M650 180L576 222M530 234L530 290M530 310L530 352', '#a79d94') + n(530, 90, 'Read1', '#bcbcbc') + n(650, 90, 'Read2', '#bcbcbc') + n(650, 170, 'Keyer1', '#2fd14c') + n(530, 156, 'Grade1', '#88a3d6', 1) + n(530, 224, 'Merge1', '#5c70ca', tc=C) + n(530, 300, 'Write1', '#eccf48') + n(530, 362, 'Viewer1', '#57504b', rx=10, tc=C)
    o += r(588, 214, 158, 200, '#282421', '#5a5049', 5, 1.2) + t(600, 234, 'Grade1', C, 13.5, w=600) + p('M730 226L738 234M738 226L730 234', D, 1.6)
    for i, (s, v) in enumerate([('blackpoint', 0), ('whitepoint', .5), ('gain', .72), ('gamma', .5), ('mask', 0), ('mix', 1)]):
        y = 258 + i * 25; o += t(656, y, s, T, 12, 'end') + r(662, y - 12, 26, 16, '#161413', rx=2) + (p('M694 %dL738 %d' % (y - 4, y - 4), L, 2) + r(692 + v * 42, y - 9, 5, 10, O if v == .72 else D, rx=1))
    k = lambda x, y, s: c(x, y, 12, Y) + t(x, y + 5, s, '#161413', 14, 'middle', 700)
    return svg(760, 430, o + k(25, 398, 1) + k(414, 92, 2) + k(414, 332, 3) + k(724, 82, 4) + k(600, 396, 5), 'The main window: toolbar, viewer, timeline, node graph and properties')


def key_range():
    o = r(40, 16, 520, 180, '#161413', L) + p('M40 196L180 196L250 30L400 30L480 196L560 196', O, 3, '#e0743a26')
    for x, y, s in [(180, 196, 'A'), (250, 30, 'B'), (400, 30, 'C'), (480, 196, 'D')]: o += p('M%d 16L%d 196' % (x, x), L, 1, e='stroke-dasharray="4 4"') + c(x, y, 6, Y) + t(x, 218, s, Y, 16, 'middle', 700)
    return svg(600, 262, o + t(32, 34, '1', D, 14, 'end') + t(32, 198, '0', D, 14, 'end') + t(300, 246, 'value of the pixel (operation)', D, 14, 'middle') + t(325, 62, 'solid', C, 15, 'middle', 600) + t(108, 184, 'clear', D, 15, 'middle') + t(520, 184, 'clear', D, 15, 'middle'), 'Range graph with the handles A, B, C and D')


def surface():
    o = ''
    for i, (x, q) in enumerate([(20, [(30, 40), (180, 26), (186, 128), (26, 142)]), (250, [(24, 50), (164, 26), (176, 138), (18, 132)]), (480, [(38, 30), (150, 44), (162, 146), (44, 122)])]):
        o += r(x, 10, 210, 160, '#24201e', L); q = [(a + x, b + 8) for a, b in q]; o += poly(q, BLUE, 2, '#7cb8e822')
        lerp = lambda a, b, k: (a[0] + (b[0] - a[0]) * k, a[1] + (b[1] - a[1]) * k)
        for k in (.25, .5, .75): o += p('M%.1f %.1fL%.1f %.1f' % (lerp(q[0], q[1], k) + lerp(q[3], q[2], k)), BLUE, .8) + p('M%.1f %.1fL%.1f %.1f' % (lerp(q[0], q[3], k) + lerp(q[1], q[2], k)), BLUE, .8)
        m = [lerp(lerp(q[0], q[1], u), lerp(q[3], q[2], u), v) for u, v in [(.14, .2), (.5, .08), (.86, .24), (.9, .8), (.46, .92), (.1, .74)]]; o += poly(m, Y, 2, e='stroke-dasharray="1 0"') + ''.join(c(a, b, 3, Y) for a, b in m) + ''.join(r(a - 4, b - 4, 8, 8, '#161413', BLUE, 0, 2) for a, b in q)
        o += t(x + 105, 194, ['reference frame', 'later', 'and later'][i], D, 14, 'middle')
    return svg(710, 206, o + arrow(232, 90, 248, 90, T) + arrow(462, 90, 478, 90, T), 'A shape and its blue surface on three frames of a turning wall')


def tracking():
    random.seed(4); pts = [(330, 60), (392, 44), (452, 86), (350, 128), (420, 140), (486, 40), (505, 128)]; o = ''; cams = [(60, 210), (150, 226), (246, 232)]
    for x, y in cams:
        for a, b in pts[:5]: o += p('M%d %dL%d %d' % (x + 8, y - 10, a, b), '#7cb8e8', .7, e='stroke-opacity=".55"')
    o += p('M34 206C90 214 150 230 280 234', O, 2.4, e='stroke-dasharray="6 5"') + ''.join('<g transform="translate(%d %d) rotate(-34)">%s</g>' % (x, y, cam(0, 0)) for x, y in cams) + ''.join(c(a, b, 5, Y) for a, b in pts)
    o += poly([(330, 200), (560, 200), (610, 256), (300, 256)], L, 1.2) + ''.join(p('M%d 200L%d 256' % (330 + i * 46, 300 + i * 62), L, 1) for i in range(1, 5)) + p('M317 226L584 226', L, 1)
    return svg(640, 272, o + t(524, 70, '3D points', Y, 15) + t(30, 266, 'path of the camera', O, 15) + t(622, 240, '', D), 'Cameras along a path look at the same 3D points')


def projection():
    o = poly([(330, 30), (480, 66), (480, 226), (330, 190)], C, 1.8, '#3a3431') + poly([(376, 74), (438, 89), (438, 158), (376, 143)], O, 2, '#e0743a55')
    o += ''.join(p('M92 150L%d %d' % q, O, 1, e='stroke-dasharray="5 4"') for q in [(376, 74), (438, 89), (438, 158), (376, 143)]) + poly([(170, 112), (196, 118), (196, 154), (170, 148)], O, 2, '#e0743a88')
    o += cam(72, 150) + '<g transform="translate(120 238) rotate(-14)">%s</g>' % cam(0, 0, 1, BLUE) + p('M148 230L330 190M148 230L480 66', BLUE, 1, e='stroke-dasharray="2 5"')
    return svg(680, 268, o + t(20, 194, 'camera of the painted frame', O, 14) + t(168, 262, 'moving camera of the shot', BLUE, 14) + t(496, 118, 'the paint lies on the card,', T, 14) + t(496, 137, 'so it moves right', T, 14) + t(170, 100, 'paint', O, 14), 'A painted frame is projected from its camera onto a card')


def deep():
    o = arrow(40, 150, 600, 150, D) + t(604, 155, 'depth', D, 14) + ''.join(r(x, 150 - h, w, h, f, rx=2) for x, w, h, f in [(110, 10, 60, '#8fa7c4'), (132, 10, 44, '#8fa7c4'), (156, 10, 72, '#8fa7c4'), (182, 10, 50, '#8fa7c4'), (206, 10, 30, '#8fa7c4'), (420, 14, 120, '#c98d5c')]) + r(300, 26, 14, 124, Y, rx=2)
    return svg(660, 214, o + t(162, 172, 'smoke: many samples', T, 14, 'middle') + t(307, 18, 'an element goes in between', Y, 14, 'middle') + t(440, 172, 'wall', T, 14, 'middle') + t(40, 204, 'one pixel, seen from the camera', D, 14) + cam(26, 100), 'The samples of one deep pixel along the depth')


def shutter():
    o = arrow(30, 96, 610, 96, D)
    for i in range(4): o += p('M%d 88L%d 104' % (90 + i * 150, 90 + i * 150), T, 1.6) + t(90 + i * 150, 124, str(1001 + i), D, 14, 'middle')
    for y, a, w, s in [(24, -.25, .5, 'centred'), (46, 0, .5, 'start'), (68, -.5, .5, 'end')]:
        for i in range(4): o += r(90 + (i + a) * 150, y - 8, w * 150, 13, O if y == 24 else '#8a5234', rx=2)
        o += t(622, y + 3, s, C if y == 24 else D, 14)
    return svg(690, 140, o, 'Shutter of 0.5 frames: centred, start and end')


def particles():
    random.seed(8); o = ''
    for i in range(46):
        k = i / 46.; a = random.uniform(-.35, .35); x = 90 + k * 330 + random.uniform(-14, 14); y = 200 - math.sin(k * 2.4) * 150 + a * 120 * k; o += c(x, y, 2 + 5 * math.sin(k * 3.1), ['#fff1c9', Y, '#f2a24b', O, '#a34a22', '#5e3322'][min(5, int(k * 6))])
    return svg(640, 240, o + c(84, 204, 7, 'none', C, 2) + arrow(84, 200, 112, 150, C) + t(20, 232, 'emit from', C, 14) + arrow(520, 60, 520, 130, BLUE) + t(532, 100, 'gravity', BLUE, 14) + arrow(470, 30, 530, 30, BLUE) + t(538, 35, 'wind', BLUE, 14) + p('M400 210L620 210', T, 3) + t(510, 232, 'collide', T, 14, 'middle') + t(20, 60, 'size, colour and opacity', D, 14) + t(20, 78, 'change over the life', D, 14), 'Particles from an emitter, with wind, gravity and a floor')


def grid():
    f = lambda u, v: (90 + u * 250 + 26 * math.sin(v * 5 + u * 2), 24 + v * 180 + 20 * math.sin(u * 6 + v * 2)); o = ''
    for i in range(11):
        o += p('M' + 'L'.join('%.1f %.1f' % f(i / 10., k / 24.) for k in range(25)), '#5a5049' if i % 5 else T, 1.1) + p('M' + 'L'.join('%.1f %.1f' % f(k / 24., i / 10.) for k in range(25)), '#5a5049' if i % 5 else T, 1.1)
    for i in range(11):
        for k in range(11):
            x, y = f(i / 10., k / 10.); bad = math.hypot(i - 9, k - 8.4) < 2.4; o += c(x, y, 3, RED if bad else GREEN)
    return svg(640, 236, o + c(410, 66, 6, GREEN) + t(424, 71, 'sure', T, 15) + c(410, 98, 6, RED) + t(424, 103, 'not sure: covered, blurred,', T, 15) + t(424, 122, 'or seen too flat', T, 15), 'A grid that follows a cloth, green where it is sure')


def handles():
    cx, cy = 150, 130; o = poly([(cx - 60, cy + 40), (cx, cy + 66), (cx + 60, cy + 40), (cx, cy + 14)], L, 1.2, '#2a2522') + poly([(cx - 60, cy + 40), (cx, cy + 66), (cx, cy), (cx - 60, cy - 26)], L, 1.2, '#4a423c') + poly([(cx + 60, cy + 40), (cx, cy + 66), (cx, cy), (cx + 60, cy - 26)], L, 1.2, '#3a3431') + poly([(cx - 60, cy - 26), (cx, cy), (cx + 60, cy - 26), (cx, cy - 52)], L, 1.2, '#5e544c')
    y = cy + 6; o += arrow(cx, y, cx, y - 118, '#58c25b', 2.6) + arrow(cx, y, cx + 104, y + 44, '#e0564a', 2.6) + arrow(cx, y, cx - 104, y + 44, '#4f8fe0', 2.6) + c(cx, y, 6, Y) + t(cx + 10, y - 104, 'y', '#58c25b', 15) + t(cx + 100, y + 32, 'x', '#e0564a', 15) + t(cx - 112, y + 32, 'z', '#4f8fe0', 15)
    for i, (k, s) in enumerate([('Q', 'select'), ('W', 'move'), ('E', 'rotate'), ('R', 'scale'), ('F', 'frame the selected'), ('H', 'look through a camera')]):
        yy = 34 + i * 34; o += r(320, yy - 14, 28, 24, '#35302c', '#4b433d') + t(334, yy + 3.5, k, C, 14, 'middle', 600) + t(360, yy + 3.5, s, T, 15)
    return svg(560, 236, o, 'A cube with its handles, and the keys of the 3D view')


def retime():
    o = r(50, 16, 330, 200, '#161413', L) + p('M50 216L380 16', L, 1.4, e='stroke-dasharray="5 5"') + p('M50 216L130 168C170 144 170 138 230 126C300 112 316 60 380 16', O, 3) + ''.join(c(a, b, 5, Y) for a, b in [(50, 216), (130, 168), (230, 126), (380, 16)])
    return svg(640, 252, o + t(215, 244, 'frame of the comp', D, 14, 'middle') + '<text transform="translate(36 118) rotate(-90)" font-size="14" fill="%s" text-anchor="middle">frame of the clip</text>' % D + t(404, 44, 'steep: fast', T, 15) + t(404, 128, 'flat: slow motion', T, 15) + t(404, 172, 'straight line: normal speed', D, 15), 'A retime curve: flat parts are slow, steep parts are fast')


def focus():
    o = cam(40, 120) + r(236, 24, 90, 176, '#62b86222', GREEN, 0, 1.2) + p('M68 120L600 120', L, 1.2)
    for x, q, f in [(130, 21, RED), (190, 10, RED), (282, 3.4, GREEN), (400, 9, BLUE), (500, 16, BLUE), (580, 21, BLUE)]: o += c(x, 120, q, f + '55', f, 1.6)
    return svg(640, 236, o + t(281, 18, 'depth of field', GREEN, 14, 'middle') + p('M281 200L281 214', GREEN, 1.6) + t(281, 230, 'focal plane', C, 14, 'middle') + t(160, 172, 'near', RED, 14, 'middle') + t(490, 172, 'far', BLUE, 14, 'middle'), 'Blur grows with the distance from the focal plane')


def folders():
    o = ''; rows = [(0, 'myShow', '$PRJ', Y), (1, '01_assets', '$AST', Y), (1, '...', '', D), (1, '05_renders', '$OUT', Y), (1, 'comps', '', T), (2, 'shot010_comp_v003.solv', '$SCN is its folder', Y)]
    for i, (k, s, v, col) in enumerate(rows):
        y = 26 + i * 34; x = 20 + k * 34; o += (p('M%d %dL%d %dL%d %d' % (x - 20, y - 24 if i else y, x - 20, y, x - 6, y), L, 1.4) if k else '') + (p('M%d %dl0 -14l8 0l3 4l13 0l0 14z' % (x, y + 8), 'none', 0, O if s != '...' else L) if not s.endswith('solv') else r(x + 3, y - 9, 15, 18, '#35302c', T, 2)) + t(x + 32, y + 5, s, C, 15.5, w=600 if v else 400) + (t(320, y + 5, v, col, 15.5, w=600))
    return svg(560, 220, o, 'Project folder with the variables')


def stream():
    o = ''
    for i, (a, b, f) in enumerate([('Read', 'file to linear', '#bcbcbc'), ('nodes', '32 bit, linear light', '#88a3d6'), ('Write', 'linear to the file', '#eccf48')]):
        x = 20 + i * 212; o += r(x, 30, 150, 56, f) + t(x + 75, 54, a, '#171310', 17, 'middle', 700) + t(x + 75, 74, b, '#171310', 13.5, 'middle') + (arrow(x + 154, 58, x + 208, 58) if i < 2 else '')
    return svg(666, 178, o + arrow(307, 90, 307, 126) + r(232, 128, 150, 40, '#57504b', rx=20) + t(307, 153, 'viewer: display + view', C, 13.5, 'middle', 600) + t(398, 153, 'only for your eyes, never in the render', D, 14), 'Colour goes from the file to linear, and back in the Write')


def splats():
    random.seed(5); o = r(0, 0, 640, 240, '#17191c', L, 6)
    for i in range(520):
        x = random.uniform(10, 630); k = random.random(); y = 150 + k * 84; g = random.choice(['#3f5a34', '#54703f', '#6d8150', '#4a4a32', '#7d8f5c']); q = 4 + k * 9
        o += '<ellipse cx="%.0f" cy="%.0f" rx="%.1f" ry="%.1f" fill="%s" fill-opacity=".55" transform="rotate(%d %.0f %.0f)"/>' % (x, y, q, q * .45, g, random.randint(-40, 40), x, y)
    for i in range(330):
        a = random.uniform(0, 6.28); d = random.random() ** .5; x = 210 + math.cos(a) * d * 92; y = 86 + math.sin(a) * d * 58; o += '<ellipse cx="%.0f" cy="%.0f" rx="7" ry="3.4" fill="%s" fill-opacity=".6" transform="rotate(%d %.0f %.0f)"/>' % (x, y, random.choice(['#4d6b3c', '#6f8d4a', '#89a35a', '#37512f']), random.randint(0, 180), x, y)
    for i in range(110): x = 210 + random.uniform(-13, 13); y = random.uniform(120, 186); o += '<ellipse cx="%.0f" cy="%.0f" rx="3" ry="9" fill="%s" fill-opacity=".7"/>' % (x, y, random.choice(['#5c4634', '#7a5f47', '#47362a']))
    o += '<ellipse cx="420" cy="196" rx="50" ry="10" fill="#0b0d08" fill-opacity=".6"/><defs><radialGradient id="ball" cx=".35" cy=".3"><stop stop-color="#fff"/><stop offset=".2" stop-color="#f0935f"/><stop offset="1" stop-color="#7c3414"/></radialGradient></defs>' + '<circle cx="410" cy="150" r="46" fill="url(#ball)"/>'
    return svg(640, 240, o, 'A tree and grass made of splats with a 3D ball in front')


def premult():
    o = ''; g = '<defs><linearGradient id="pmA"><stop stop-color="#fff"/><stop offset=".55" stop-color="#fff"/><stop offset="1" stop-color="#000"/></linearGradient><linearGradient id="pmC"><stop stop-color="#e0743a"/><stop offset=".55" stop-color="#e0743a"/><stop offset="1" stop-color="#000"/></linearGradient></defs>'
    for x, f, a in [(20, '#e0743a', 'colour'), (240, 'url(#pmA)', 'alpha'), (460, 'url(#pmC)', 'premultiplied')]: o += r(x, 20, 160, 90, f, L) + t(x + 80, 134, a, C if x == 460 else T, 15, 'middle')
    return svg(640, 148, g + o + t(210, 74, 'x', C, 24, 'middle', 600) + t(430, 74, '=', C, 24, 'middle', 600), 'Colour times alpha is the premultiplied picture')


def bbox():
    o = r(180, 40, 280, 158, '#24201e', C, 0, 2) + t(190, 60, 'format', C, 14) + r(110, 84, 210, 84, '#e0743a2a', O, 0, 1.6, 'stroke-dasharray="5 4"') + '<ellipse cx="215" cy="126" rx="96" ry="34" fill="#e0743a88"/>' + t(170, 160, 'box of an', O, 14, 'end') .replace('y="160.0"', 'y="188.0"') + t(170, 206, 'element', O, 14, 'end')
    return svg(640, 216, o + t(484, 108, 'What is outside of the', T, 14) + t(484, 126, 'format is still there', T, 14) + t(484, 144, 'when it moves in.', T, 14), 'The box of an element reaches out of the format')
