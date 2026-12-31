"""Directives of the SOLVFX manual (plain Sphinx, no other packages):

.. nodes:: caption        a node setup, drawn like in the Node Graph
   :name: @doc            name: Label category column,row "note"
                          a > b   a > b.input
.. drawing:: name         a picture of drawings.py
.. compare:: before.jpg after.jpg      with a slider. The caption is the content. :labels: before, after
.. shots::                pictures next to each other:  file.jpg | caption
.. cards::                page | picture (file, drawing:name or nodes:...) | text
"""
import os, re, sys
from html import escape
from docutils import nodes
from docutils.parsers.rst import Directive, directives
from sphinx import addnodes
import drawings

COL = {'image': ('#cfcfcf', '#a8a8a8'), 'write': ('#f5dc58', '#d9bd35'), 'color': ('#9cb5e6', '#7792c6'), 'filter': ('#f2ad74', '#d4844a'), 'merge': ('#6c80d8', '#4c62bc'), 'transform': ('#d3a9ea', '#ad80c8'), 'draw': ('#8bd98b', '#62b862'),
       'keyer': ('#3fe35c', '#1cbf3a'), 'channel': ('#ac5683', '#98406d'), 'time': ('#c9bea3', '#a89c7f'), '3d': ('#6f9c4e', '#537f35'), 'deep': ('#7fa9b5', '#5d8794'), 'other': ('#bcbcbc', '#969696'), 'viewer': ('#57504b', '#3f3935'), 'dot': ('#bcbcbc', '#969696')}
_n = [0]


def graph(lines, pad=16, arrow=True):
    """node setup as svg"""
    CW, RH, BW, BH = 158, 66, 126, 30
    nd, ed = {}, []
    for l in lines:
        l = l.strip()
        if not l: continue
        m = re.match(r'^(\w+):\s*(.*?)\s+(\w+)\s+(-?[\d.]+),(-?[\d.]+)\s*(?:"(.*)")?$', l)
        if m and m.group(3) in COL: nd[m.group(1)] = (m.group(2), m.group(3), float(m.group(4)), float(m.group(5)), m.group(6)); continue
        m = re.match(r'^(\w+)\s*>\s*(\w+)(?:\.(.+))?$', l)
        if not m or m.group(1) not in nd or m.group(2) not in nd: raise ValueError('nodes: cannot read "%s"' % l)
        ed.append((m.group(1), m.group(2), m.group(3) or ''))
    _n[0] += 1; u = 'g%d' % _n[0]
    minc = min(v[2] for v in nd.values()); minr = min(v[3] for v in nd.values())
    X = lambda c: pad + BW / 2 + (c - minc) * CW
    Y = lambda r: pad + BH / 2 + (r - minr) * RH
    W = max(X(v[2]) + BW / 2 + (6.6 * len(v[4]) + 14 if v[4] else 0) for v in nd.values()) + pad; H = max(Y(v[3]) for v in nd.values()) + BH / 2 + pad
    o = []; into = {}
    for a, b, t in ed: into.setdefault(b, []).append((a, t))
    half = lambda k: (6, 6) if nd[k][1] == 'dot' else (BW / 2, BH / 2)
    for b, src in into.items():
        bx, by = X(nd[b][2]), Y(nd[b][3]); hw, hh = half(b)
        side = [s for s in src if abs(Y(nd[s[0]][3]) - by) < RH * .3 or s[1].startswith('mask')]
        top = sorted([s for s in src if s not in side], key=lambda s: X(nd[s[0]][2]))
        for i, (a, t) in enumerate(top + side):
            ax, ay = X(nd[a][2]), Y(nd[a][3]); aw, ah = half(a)
            if (a, t) in side:
                d = 1 if ax > bx else -1; x2, y2 = bx + d * hw, by
                x1, y1 = (ax - d * aw, ay) if abs(ay - by) < 3 else (ax, ay + ah)
            else:
                k = len(top); x2 = bx + (0 if k == 1 else (i / (k - 1.) - .5) * hw * 1.25); y2 = by - hh; x1, y1 = ax, ay + ah
                if y1 > y2: y1 = ay - ah
            L = max(1, ((x2 - x1) ** 2 + (y2 - y1) ** 2) ** .5); dx, dy = (x2 - x1) / L, (y2 - y1) / L
            o.append('<path d="M%.1f %.1fL%.1f %.1f" stroke="#a79d94" stroke-width="1.6"/>' % (x1, y1, x2 - dx * 7, y2 - dy * 7))
            o.append('<path d="M%.1f %.1fL%.1f %.1fL%.1f %.1fz" fill="#a79d94"/>' % (x2, y2, x2 - dx * 9 - dy * 4, y2 - dy * 9 + dx * 4, x2 - dx * 9 + dy * 4, y2 - dy * 9 - dx * 4))
            if t:
                q = min(24, L * .45); tx, ty = x2 - dx * q, y2 - dy * q
                if (a, t) in side: o.append('<text x="%.1f" y="%.1f" font-size="12.5" fill="#cfc8c1" stroke="#1a1716" stroke-width="4" paint-order="stroke" text-anchor="middle">%s</text>' % ((x1 + x2) / 2 if abs(ay - by) < 3 else tx + 6, min(ty, by) - 6, escape(t)))
                else:
                    r = dx < .02; o.append('<text x="%.1f" y="%.1f" font-size="12.5" fill="#cfc8c1" stroke="#1a1716" stroke-width="4" paint-order="stroke" text-anchor="%s">%s</text>' % (tx + (7 if r else -7), ty + 1, 'start' if r else 'end', escape(t)))
    for k, (label, cat, c, r, note) in nd.items():
        x, y = X(c), Y(r); col = COL[cat]
        if cat == 'dot': o.append('<circle cx="%.1f" cy="%.1f" r="6" fill="%s"/>' % (x, y, col[0])); continue
        o.append('<rect x="%.1f" y="%.1f" width="%d" height="%d" rx="%d" fill="url(#%s%s)"/>' % (x - BW / 2, y - BH / 2, BW, BH, 15 if cat == 'viewer' else 3, u, cat))
        fs = 14 if len(label) < 17 else 14 * 16.5 / len(label)
        o.append('<text x="%.1f" y="%.1f" font-size="%.1f" font-weight="600" text-anchor="middle" fill="%s">%s</text>' % (x, y + 4.8, fs, '#ede6df' if cat in ('viewer', 'channel', 'merge') else '#171310', escape(label)))
        if note: o.append('<text x="%.1f" y="%.1f" font-size="13" fill="#b5aba1">%s</text>' % (x + BW / 2 + 9, y + 4.5, escape(note)))
    g = ''.join('<linearGradient id="%s%s" x2="0" y2="1"><stop stop-color="%s"/><stop offset="1" stop-color="%s"/></linearGradient>' % ((u, c) + COL[c]) for c in sorted({v[1] for v in nd.values()}))
    return '<svg viewBox="0 0 %d %d" width="%d" fill="none" role="img" aria-label="%s"><defs>%s</defs>%s</svg>' % (W, H, W, escape('Node setup: ' + ', '.join(v[0] for v in nd.values())), g, ''.join(o))


def static(env, f):
    """path of a file of _static/img from this page"""
    if not os.path.exists(os.path.join(env.srcdir, '_static', 'img', f)): raise ValueError('no picture %s' % f)
    return '../' * env.docname.count('/') + '_static/img/' + f


def raw(html): return nodes.raw('', html, format='html')


class Base(Directive):
    has_content = True; final_argument_whitespace = True; optional_arguments = 1
    def run(self):
        self.env = self.state.document.settings.env
        try: return self.make()
        except (ValueError, KeyError) as e: return [self.state.document.reporter.error(str(e), line=self.lineno)]
    def inline(self, text):
        n, m = self.state.inline_text(text, self.lineno); return n + m
    def figure(self, inner, caption, box=True):
        out = [raw('<figure class="sv-fig"><div class="%s">%s</div>' % ('sv-box sv-scroll' if box else '', inner))]
        if caption: out += [raw('<figcaption>'), nodes.inline('', '', *self.inline(caption)), raw('</figcaption>')]
        return out + [raw('</figure>')]


class Nodes(Base):
    def make(self): return self.figure(graph(self.content), self.arguments[0] if self.arguments else '')


class Drawing(Base):
    required_arguments = 1; optional_arguments = 0
    def make(self): return self.figure(getattr(drawings, self.arguments[0].replace('-', '_'))(), ' '.join(self.content))


class Compare(Base):
    required_arguments = 2; optional_arguments = 0; final_argument_whitespace = False; option_spec = {'labels': directives.unchanged}
    def make(self):
        a, b = (static(self.env, f) for f in self.arguments); l = [x.strip() for x in self.options.get('labels', 'before, after').split(',')]
        return self.figure('<div class="sv-compare"><img src="%s" alt="%s"><img class="b" src="%s" alt="%s"><span class="l1">%s</span><span class="l2">%s</span><i class="k"></i><input type="range" min="0" max="100" value="50" aria-label="compare"></div>' % (a, l[0], b, l[1], l[0], l[1]), ' '.join(self.content), False)


class Shots(Base):
    optional_arguments = 0
    def make(self):
        out = [raw('<div class="sv-row%s">' % (' two' if len([l for l in self.content if l.strip()]) == 4 else ''))]
        for l in self.content:
            if not l.strip(): continue
            f, t = [x.strip() for x in l.split('|', 1)]; out += [raw('<figure><img src="%s" alt=""><figcaption>' % static(self.env, f)), nodes.inline('', '', *self.inline(t)), raw('</figcaption></figure>')]
        return out + [raw('</div>')]


class card(nodes.General, nodes.Element): pass


class Cards(Base):
    optional_arguments = 0
    def make(self):
        out = [raw('<div class="sv-cards">')]
        for l in self.content:
            if not l.strip(): continue
            page, pic, text = [x.strip() for x in l.split('|', 2)]; doc = page if '/' in page or page.startswith('_') else os.path.join(os.path.dirname(self.env.docname), page).lstrip('/')
            if pic.startswith('drawing:'): p = getattr(drawings, pic[8:].replace('-', '_'))()
            elif pic: p = '<img src="%s" alt="">' % static(self.env, pic)
            else: p = ''
            c = card(); c['doc'] = doc; c['pic'] = p; c['text'] = text; out.append(c)
        return out + [raw('</div>')]


def resolve(app, doctree, docname):
    for c in list(doctree.findall(card) if hasattr(doctree, 'findall') else doctree.traverse(card)):
        if c['doc'] not in app.env.titles: raise Exception('cards: no page %s' % c['doc'])
        if app.builder.format != 'html': c.parent.remove(c); continue
        t = app.env.titles[c['doc']].astext(); pic = '<span class="pic">%s</span>' % c['pic'] if c['pic'] else ''
        c.replace_self(raw('<a class="sv-card" href="%s">%s<span class="t">%s</span><span class="d">%s</span></a>' % (app.builder.get_relative_uri(docname, c['doc']), pic, escape(t), escape(c['text']))))


class Steps(Base):
    optional_arguments = 0
    def make(self):
        c = nodes.container(classes=['sv-steps']); self.state.nested_parse(self.content, self.content_offset, c); return [c]


def setup(app):
    app.add_node(card)
    for n, c in (('nodes', Nodes), ('drawing', Drawing), ('compare', Compare), ('shots', Shots), ('cards', Cards), ('steps', Steps)): app.add_directive(n, c)
    app.connect('doctree-resolved', resolve)
    return {'version': '1', 'parallel_read_safe': True, 'parallel_write_safe': True}
