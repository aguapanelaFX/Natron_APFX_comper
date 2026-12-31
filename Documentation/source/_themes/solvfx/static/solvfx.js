// SOLVFX manual. Also used by the pages that the application makes itself (nodes, groups, preferences).
(function () {
  'use strict';
  var root = document.documentElement, d = document;
  function q(s, e) { return (e || d).querySelector(s); }
  function all(s, e) { return Array.prototype.slice.call((e || d).querySelectorAll(s)); }
  try { var t = localStorage.getItem('sv-theme'); if (t) root.setAttribute('data-theme', t); } catch (e) {}
  function setup() {
    var th = q('.sv-theme');
    function name() { th.textContent = root.getAttribute('data-theme') === 'light' ? 'dark' : 'light'; }
    if (th) { name(); th.onclick = function () { var n = root.getAttribute('data-theme') === 'light' ? 'dark' : 'light'; root.setAttribute('data-theme', n); try { localStorage.setItem('sv-theme', n); } catch (e) {} name(); }; }
    var b = q('.sv-burger'); if (b) b.onclick = function () { d.body.classList.toggle('menu'); };
    var m = q('.sv-main'); if (m) m.addEventListener('click', function () { d.body.classList.remove('menu'); });
    d.addEventListener('keydown', function (e) { var i = q('.sv-search input'); if (e.key === '/' && i && !/INPUT|TEXTAREA/.test(d.activeElement.tagName)) { e.preventDefault(); i.focus(); } });
    var cur = q('.sv-side a.current:not([href$="#"])') || q('.sv-side li.current'); var side = q('.sv-side'); if (cur && side && cur.getBoundingClientRect().top > innerHeight * .8) side.scrollTop = cur.getBoundingClientRect().top - innerHeight / 2;
    all('.sv-compare').forEach(function (c) { var r = q('input', c); function f() { c.style.setProperty('--x', r.value + '%'); } r.addEventListener('input', f); f(); });
    // on this page: mark where we are
    var links = all('.sv-toc a').filter(function (a) { return a.hash.length > 1; }), heads = links.map(function (a) { return d.getElementById(decodeURIComponent(a.hash.slice(1))); });
    function spy() { var k = -1; heads.forEach(function (h, i) { if (h && h.getBoundingClientRect().top < 140) k = i; }); links.forEach(function (a, i) { a.classList.toggle('on', i === k); }); }
    if (links.length) { addEventListener('scroll', spy, { passive: true }); spy(); }
    all('.sv-main table').forEach(function (x) { if (x.parentNode.className === 'sv-wide') return; var w = d.createElement('div'); w.className = 'sv-wide'; x.parentNode.insertBefore(w, x); w.appendChild(x); });
  }
  function live() { // a page made by the application: give it the same bar and menu as the others
    var doc = q('.document'); if (!doc) return setup();
    fetch('/index.html').then(function (r) { return r.text(); }).then(function (h) {
      var p = new DOMParser().parseFromString(h, 'text/html'), top = q('.sv-top', p), side = q('.sv-side', p); if (!top || !side) return;
      [top, side].forEach(function (e) { all('[href],[src],[action]', e).forEach(function (x) { ['href', 'src', 'action'].forEach(function (n) { var v = x.getAttribute(n); if (v && !/^(\/|https?:|#)/.test(v)) x.setAttribute(n, '/' + v); if (v === '#') x.setAttribute(n, '/index.html'); }); }); all('.current', e).forEach(function (x) { x.classList.remove('current'); }); });
      var head = q('#header'), rel = q('.related'), page = d.createElement('div'), main = d.createElement('main'); page.className = 'sv-page'; main.className = 'sv-main body';
      if (rel) main.appendChild(rel); main.appendChild(doc); page.appendChild(d.importNode(side, true)); page.appendChild(main);
      if (head) head.remove(); d.body.className = 'sv live'; d.body.insertBefore(page, d.body.firstChild); d.body.insertBefore(d.importNode(top, true), page);
    }).catch(function () {}).then(setup);
  }
  function go() { if (d.body.classList.contains('sv')) setup(); else live(); }
  if (d.readyState === 'loading') d.addEventListener('DOMContentLoaded', go); else go();
})();
