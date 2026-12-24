// Reader view for website apps (manifest.json with "url" and "reader").
//
// Websites open in the device's regular browser, with its own identity, cookies
// and keyboard. This script runs there on the app's site, in a separate
// JavaScript world. The page loads undisturbed; once its text is there, it is
// laid out as pages to tap through, without scrolling. The script downloads
// nothing but the pictures on the pages being read, and stores no articles.
//
// APP is the app's manifest, put in front of this file by libtolinom.
(() => {
'use strict';
const cfg = APP.reader || {};
const onSite = h => (cfg.hosts || []).some(x => h === x || h.endsWith('.' + x));
if (window !== window.top || !onSite(location.hostname)) return;

const T = Object.assign({
  menu: 'Sections', original: 'Original page', reader: 'Reader', smaller: 'Smaller text', larger: 'Larger text',
  login: 'Log in', account: 'Account', loggedIn: 'Logged in', loggedOut: 'Not logged in', loading: 'Loading …',
  time: 'Text after', server: 'server', paywall: 'This article is for subscribers. Log in through the account button.',
}, cfg.text || {});

const store = {
  get(k, d) { try { return JSON.parse(localStorage.getItem('th-' + k)) ?? d; } catch { return d; } },
  set(k, v) { try { localStorage.setItem('th-' + k, JSON.stringify(v)); } catch {} },
};
const session = {
  get(k) { try { return sessionStorage.getItem('th-' + k); } catch { return null; } },
  set(k, v) { try { sessionStorage.setItem('th-' + k, v); } catch {} },
};
const here = location.origin + location.pathname;

// ---------------------------------------------------------------- reading

const clean = s => (s || '').replace(/­/g, '').replace(/\s+/g, ' ').trim();
const JUNK = 'script,style,noscript,template,nav,aside,footer,form,button,iframe,svg,video,audio,' +
  '[hidden],[aria-hidden="true"],[role="navigation"],[role="dialog"]' + (cfg.remove ? ',' + cfg.remove : '');

// Whether the site itself shows an element. Asking for computed styles makes the
// browser style the whole page, which takes seconds on this processor. So it is
// asked only where it matters: on login pages, and in locked articles, where
// text the site hides must stay hidden.
function styled(el) {
  for (; el && el !== document.body; el = el.parentElement) if (getComputedStyle(el).display === 'none') return false;
  return true;
}
let locked = false;
const seen = el => !locked || styled(el);

function articleRoot() {
  if (cfg.body) { const el = document.querySelector(cfg.body); if (el) return el; }
  // The element whose own paragraphs hold the most text.
  const score = new Map();
  for (const p of document.querySelectorAll('p')) {
    if (p.closest(JUNK)) continue;
    const text = clean(p.textContent);
    if (text.length < 60) continue;
    const linked = [...p.querySelectorAll('a')].reduce((n, a) => n + clean(a.textContent).length, 0);
    if (linked > text.length / 2) continue;
    let el = p.parentElement, share = 1;
    for (let i = 0; i < 4 && el && el !== document.body; i++, el = el.parentElement, share *= .8)
      score.set(el, (score.get(el) || 0) + text.length * share);
  }
  let best = null, top = 0;
  for (const [el, s] of score) if (s > top) { best = el; top = s; }
  return best;
}

const safeUrl = (u, base) => { try { const x = new URL(u, base || location.href); return /^https?:$/.test(x.protocol) ? x.href : ''; } catch { return ''; } };

// Address of the smallest version that is at least `min` pixels wide.
function imageOf(img, min) {
  const sets = [img.getAttribute('srcset'), img.dataset.srcset,
    ...[...(img.closest('picture')?.querySelectorAll('source') || [])].map(x => x.getAttribute('srcset') || x.dataset.srcset)];
  const list = sets.filter(Boolean).flatMap(x => x.split(/,\s+/)).map(x => x.trim().split(/\s+/))
    .map(([u, w]) => [u, /w$/.test(w || '') ? parseInt(w) : 0]).filter(x => x[1]).sort((x, y) => x[1] - y[1]);
  const fit = list.find(x => x[1] >= min) || list[list.length - 1];
  for (const u of [fit && fit[0], img.getAttribute('src'), img.dataset.src]) {
    const url = u && !/^data:/.test(u) ? safeUrl(u) : '';
    if (url) return url;
  }
  return '';
}
// Our copy. It gets its address only when its page is about to be read, and its
// shape right away, so that text does not move when it arrives.
function picture(from, min) {
  const url = imageOf(from, min);
  if (!url) return null;
  const i = document.createElement('img'), w = +from.getAttribute('width'), h = +from.getAttribute('height');
  i.dataset.u = url;
  i.dataset.r = w > 0 && h > 0 ? (w / h).toFixed(3) : '1.5';
  i.decoding = 'async';
  return i;
}

// Rebuild the text from known element types only; everything else is dropped.
function copyInline(from, to) {
  for (const n of from.childNodes) {
    if (n.nodeType === 3) to.append(n.nodeValue.replace(/\s+/g, ' '));
    if (n.nodeType !== 1 || n.matches(JUNK)) continue;
    const tag = n.localName;
    if (tag === 'br') { to.append(document.createElement('br')); continue; }
    let t = to;
    if (tag === 'a' && safeUrl(n.getAttribute('href') || '')) {
      t = document.createElement('a'); t.href = safeUrl(n.getAttribute('href')); to.append(t);
    } else if (/^(b|strong|em|i|sub|sup)$/.test(tag)) { t = document.createElement(tag); to.append(t); }
    copyInline(n, t);
  }
  return to;
}

// Live blogs are built by a script, but their entries are also in the page as
// standard structured data (schema.org LiveBlogPosting).
function readLive() {
  for (const e of document.querySelectorAll('script[type="application/ld+json"]')) {
    if (!e.textContent.includes('LiveBlogPosting')) continue;
    let data;
    try { data = JSON.parse(e.textContent); } catch { continue; }
    const live = [data, data['@graph']].flat(2).find(x => x && [x['@type']].flat().includes('LiveBlogPosting'));
    const posts = [live?.liveBlogUpdate || []].flat();
    if (!posts.length) continue;
    const plain = t => new DOMParser().parseFromString(String(t || ''), 'text/html').body.textContent;
    const out = document.createDocumentFragment();
    const add = (tag, text, cls) => {
      text = clean(text);
      if (!text) return 0;
      const el = document.createElement(tag); el.textContent = text; if (cls) el.className = cls; out.append(el);
      return text.length;
    };
    add('h1', (plain(live.headline || live.name) || document.querySelector('h1')?.textContent || document.title).replace(/\s*\|[^|]*$/, ''));
    add('p', plain(live.description), 'intro');
    let size = 0;
    for (const p of posts) {
      const at = new Date(p.datePublished || p.dateModified);
      const today = at.toDateString() === new Date().toDateString();
      const time = isNaN(at) ? '' : at.toLocaleString(cfg.lang || undefined, today ? { hour: '2-digit', minute: '2-digit' }
        : { day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit' });
      const title = plain(p.headline);
      add('h2', title);
      add('p', time, 'by');
      // Often one string: headline and paragraphs run together.
      let text = plain(p.articleBody).trim();
      if (title && text.startsWith(title.trim())) text = text.slice(title.trim().length);
      for (const part of text.split(/\n+|(?<=[a-zäöüß]{2}[.!?][“"]?)(?=[A-ZÄÖÜ„])/)) size += add('p', part);
    }
    if (size > 200) return { kind: 'article', body: out, size: size + 1000 };
  }
  return null;
}

function readArticle() {
  const live = readLive();
  if (live) return live;
  // The data may come after the headline: do not show other text meanwhile.
  if (document.readyState === 'loading' && cfg.live && new RegExp(cfg.live).test(location.pathname)) return null;
  const root = articleRoot();
  if (!root) return null;
  const h1 = [...document.querySelectorAll('h1')].find(h => clean(h.textContent).length > 8);
  const out = document.createDocumentFragment();
  let length = 0;
  const add = (tag, from) => {
    const el = document.createElement(tag);
    copyInline(from, el);
    if (clean(el.textContent)) { out.append(el); length += clean(el.textContent).length; }
  };
  const images = new Set();
  const addImage = img => {
    const w = img.naturalWidth || +img.getAttribute('width') || 0;
    const i = w && w < 200 ? null : picture(img, 640);
    if (!i || images.has(i.dataset.u)) return;
    images.add(i.dataset.u);
    const f = document.createElement('figure');
    f.append(i);
    const cap = img.closest('figure')?.querySelector('figcaption');
    if (cap && clean(cap.textContent)) copyInline(cap, f.appendChild(document.createElement('figcaption')));
    out.append(f);
  };
  const walk = el => {
    for (const n of el.children) {
      if (n.matches(JUNK) || n === h1 || !seen(n)) continue;
      const tag = n.localName;
      if (/^h[2-6]$/.test(tag)) add('h2', n);
      else if (tag === 'p') { n.querySelectorAll('img').forEach(addImage); add('p', n); }
      else if (tag === 'blockquote') add('blockquote', n);
      else if (tag === 'ul' || tag === 'ol') {
        for (const li of n.children) if (li.localName === 'li') add('li', li);
      } else if (tag === 'img') addImage(n);
      else if (tag === 'figure') n.querySelectorAll('img').forEach(addImage);
      else if (n.children.length) walk(n);
      else if (clean(n.textContent).length > 80) add('p', n);
    }
  };
  walk(root);
  const paywall = cfg.paywall && document.querySelector(cfg.paywall);
  if (length < 350 && !(paywall && h1)) return null;
  const head = document.createDocumentFragment();
  if (h1) { const t = document.createElement('h1'); t.textContent = clean(h1.textContent).replace(/\s*\|[^|]{2,20}$/, ''); head.append(t); }
  const intro = document.querySelector('meta[name="description"]')?.content;
  if (clean(intro) && !clean(out.textContent).includes(clean(intro).slice(0, 60))) {
    const p = document.createElement('p'); p.className = 'intro'; p.textContent = clean(intro); head.append(p);
  }
  const by = [document.querySelector('meta[name="author"]')?.content,
              document.querySelector('time[datetime]')?.textContent].map(clean).filter(Boolean).join(' · ');
  if (by) { const p = document.createElement('p'); p.className = 'by'; p.textContent = by; head.append(p); }
  head.append(out);
  if (paywall) { const p = document.createElement('p'); p.className = 'note'; p.textContent = T.paywall; head.append(p); }
  return { kind: 'article', body: head, size: length };
}

function readList() {
  const items = new Map();
  for (const a of document.querySelectorAll('a[href]')) {
    if (a.closest('nav,footer,[role="navigation"],[role="dialog"]')) continue;
    const url = safeUrl(a.getAttribute('href')).split('#')[0];
    if (!url || !onSite(new URL(url).hostname) || url.split('?')[0] === here) continue;
    if (cfg.article && !new RegExp(cfg.article).test(new URL(url).pathname)) continue;
    const box = a.closest('article,li,section > div') || a;
    const h = a.querySelector('h1,h2,h3,h4') || a.closest('h1,h2,h3,h4');
    let title = clean((h || a).textContent);
    if (cfg.mark) title = title.replace(new RegExp(cfg.mark[0]), cfg.mark[1]);
    if (title.length < 20 || title.length > 220 || (!h && !cfg.article)) continue;
    const old = items.get(url);
    if (old && (old.strong || !h)) continue;
    const p = h && box !== a ? [...box.querySelectorAll('p')].map(x => clean(x.textContent)).find(x => x.length > 50 && !title.includes(x)) : '';
    let pic = [...box.querySelectorAll('img')].map(x => picture(x, 200)).find(Boolean);
    // Lead stories have their picture outside the box: take one nearby, unless
    // a headline before this one is closer to it.
    for (let e = box.parentElement, i = 0; !pic && h && e && i < 2; e = e.parentElement, i++) {
      const near = [...e.querySelectorAll('img')], heads = [...e.querySelectorAll('h1,h2,h3,h4')];
      if (near.length > 1 || heads.length > 3) break;
      if (near.length && heads.find(x => clean(x.textContent)) === h) pic = picture(near[0], 200);
    }
    items.set(url, { url, title, text: p || '', image: pic ? pic.dataset.u : '', strong: !!h });
  }
  return items.size < 4 ? null : listView([...items.values()].slice(0, 80));
}

function listView(items) {
  const out = document.createDocumentFragment();
  const h = document.createElement('h1');
  const current = (cfg.sections || []).find(([, u]) => safeUrl(u, APP.url).split('?')[0] === here);
  h.textContent = current ? current[0] : APP.name;
  out.append(h);
  for (const it of items) {
    const a = document.createElement('a'); a.className = 'item'; a.href = it.url;
    const d = document.createElement('div');
    const t = document.createElement('b'); t.textContent = it.title; d.append(t);
    if (it.text) { const x = document.createElement('span'); x.textContent = it.text; d.append(x); }
    a.append(d);
    if (it.image) { const i = document.createElement('img'); i.dataset.u = it.image; i.decoding = 'async'; a.append(i); }
    out.append(a);
  }
  return { kind: 'list', body: out, size: items.length, items };
}

function read() {
  locked = !!(cfg.paywall && document.querySelector(cfg.paywall));
  const isArticle = !cfg.article || new RegExp(cfg.article).test(location.pathname);
  return (isArticle && readArticle()) || readList();
}

// ---------------------------------------------------------------- the view

// Sizes below are for a 1072 pixel wide page; the browser may be zoomed.
// Asked once, before there is a page: later it would force a layout.
let width = innerWidth;
const scale = () => width / 1072;
const GAP = 108;
const css = () => CSS.replace(/(\d+)px/g, (_, n) => (n * scale()).toFixed(2) + 'px');
const CSS = `
:host{all:initial}
*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;user-select:none}
#v{position:fixed;inset:0;background:#fff;color:#000;z-index:2147483647;display:flex;flex-direction:column;contain:strict;
   font-family:"Rakuten Serif","Noto Serif","DejaVu Serif",Georgia,serif;visibility:visible}
#bar{display:flex;align-items:center;height:84px;flex:none;border-bottom:2px solid #000;font:32px "Noto Sans","DejaVu Sans",sans-serif;padding:0 12px}
#bar button{all:unset;height:84px;min-width:84px;padding:0 16px;box-sizing:border-box;display:flex;align-items:center;justify-content:center;gap:12px;cursor:pointer;white-space:nowrap}
#bar button:active{background:#ddd}
#bar svg{width:44px;height:44px;fill:none;stroke:#000;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#bar #n{margin-left:auto;padding:0 12px;color:#333}
#a{flex:1;min-height:0;padding:28px 54px 24px;touch-action:none}
/* Lists are links all over, so they get a bar for turning the page. */
#t{display:none;flex:none;height:104px;border-top:2px solid #000}
.list #t{display:flex}
#t button{all:unset;flex:1;display:flex;align-items:center;justify-content:center;cursor:pointer}
#t button+button{border-left:2px solid #000}
#t button:active{background:#ddd}
#t button.off svg{opacity:.2}
#t svg{width:56px;height:56px;fill:none;stroke:#000;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#p{height:100%;overflow:hidden;position:relative}
#c{height:100%;position:relative;column-fill:auto;column-gap:108px;font-size:var(--size);line-height:1.45;hyphens:auto}
#c h1{font-size:1.45em;line-height:1.2;margin-bottom:.5em;hyphens:manual}
#c h2{font-size:1.12em;line-height:1.25;margin:1em 0 .4em;break-after:avoid}
#c p,#c li,#c blockquote{margin-bottom:.65em;orphans:2;widows:2;overflow-wrap:break-word}
#c li{margin-left:1.1em}#c blockquote{margin-left:1em;font-style:italic}
#c .intro{font-weight:bold}#c .by,#c figcaption{font-size:.72em;color:#333}
#c .note{border:2px solid #000;padding:.6em .8em}
#c a{color:#000;text-decoration:underline;text-decoration-thickness:2px;text-underline-offset:5px}
#c figure{break-inside:avoid;margin:.3em 0 .9em}
#c figure img{display:block;margin:0 auto .3em;object-fit:contain}
#c a.item{display:flex;gap:28px;align-items:flex-start;break-inside:avoid;text-decoration:none;border-bottom:2px solid #bbb;padding:.5em 0}
#c a.item div{flex:1;min-width:0}
#c a.item img{flex:none;width:196px;height:132px;object-fit:cover;margin-top:.2em}
#c a.item b{display:block;line-height:1.25}
#c a.item span{display:-webkit-box;font-size:.8em;line-height:1.35;margin-top:.25em;overflow:hidden;-webkit-line-clamp:3;-webkit-box-orient:vertical}
.m{position:absolute;left:0;right:0;top:84px;bottom:0;background:#fff;display:none;
   grid-template-columns:1fr 1fr;align-content:start;font:36px "Noto Sans","DejaVu Sans",sans-serif}
.m.on{display:grid}
.m button{all:unset;padding:26px 54px;border-bottom:2px solid #bbb;cursor:pointer}
.m button.x{background:#eee}
.m p{grid-column:1/3;padding:30px 54px;border-bottom:2px solid #bbb;line-height:1.5;white-space:pre-line}
`;
const ICONS = {
  back: '<path d="M15 5l-7 7 7 7"/>',
  next: '<path d="M9 5l7 7-7 7"/>',
  home: '<path d="M4 11l8-7 8 7v9h-5v-6H9v6H4z"/>',
  reload: '<path d="M19 12a7 7 0 1 1-2-4.9M19 3v5h-5"/>',
  menu: '<path d="M4 6h16M4 12h16M4 18h16"/>',
  in: '<circle cx="10" cy="8" r="4"/><path d="M3 20c0-4 3-6 7-6 1.5 0 2.8.3 4 .8M15 18l2.5 2.5L22 15"/>',
  out: '<circle cx="12" cy="8" r="4"/><path d="M5 20c0-4 3-6 7-6s7 2 7 6"/>',
  exit: '<path d="M6 6l12 12M18 6L6 18"/>',
};

let host, root, page = 0, pages = 1, shown = null, firstText = 0;
const $ = id => root.getElementById(id);

// true, false, or null if the site gives no hint.
function loggedIn() {
  const names = (cfg.loginCookies || []).filter(Boolean);
  if (names.some(n => new RegExp('(^|;\\s*)' + n + '=').test(document.cookie))) return true;
  let out = null;
  for (const e of document.querySelectorAll('a,button')) {
    const t = clean(e.textContent).toLowerCase();
    if (t.length > 25) continue;
    if (/^(abmelden|ausloggen|log ?out|sign ?out)$/.test(t)) return true;
    if (/^(anmelden|einloggen|log ?in|sign ?in)$/.test(t)) out = false;
  }
  return out;
}

function build() {
  host = document.createElement('th-reader');
  root = host.attachShadow({ mode: 'closed' });
  const style = document.createElement('style'); style.textContent = css(); root.append(style);
  const v = document.createElement('div'); v.id = 'v'; v.lang = document.documentElement.lang || cfg.lang || '';
  v.innerHTML = '<div id="bar"></div><div id="a"><div id="p"><div id="c"></div></div></div><div id="t"></div>' +
                '<div id="m" class="m"></div><div id="i" class="m"></div>';
  root.append(v);
  const button = (id, icon, fn, label) => {
    const b = document.createElement('button'); b.id = id;
    b.innerHTML = `<svg viewBox="0 0 24 24">${ICONS[icon]}</svg>`;
    if (label) b.append(label);
    b.onclick = fn; $('bar').append(b);
  };
  const panel = id => { for (const x of ['m', 'i']) $(x).classList.toggle('on', x === id && !$(x).classList.contains('on')); };
  button('b', 'back', () => { loading(); history.back(); });
  button('h', 'home', () => go(APP.url));
  button('r', 'reload', () => { loading(); location.reload(); });
  button('o', 'menu', () => panel('m'), T.menu);
  const n = document.createElement('span'); n.id = 'n'; $('bar').append(n);
  button('u', 'out', () => { account(); panel('i'); });
  // Nickel closes the browser when a website app asks to print.
  if (!APP.window || APP.window === 'page') button('x', 'exit', () => { $('c').textContent = ''; window.stop(); window.print(); });

  for (const [icon, d] of [['back', -1], ['next', 1]]) {
    const b = document.createElement('button'); b.id = 't' + icon;
    b.innerHTML = `<svg viewBox="0 0 24 24">${ICONS[icon]}</svg>`;
    b.onclick = () => turn(d); $('t').append(b);
  }

  const entry = (into, label, fn, x) => {
    const b = document.createElement('button'); b.textContent = label; if (x) b.className = 'x';
    b.onclick = () => { panel(''); fn(); }; $(into).append(b);
  };
  for (const [name, url] of cfg.sections || []) entry('m', name, () => go(safeUrl(url, APP.url)));
  entry('m', T.smaller, () => resize(-3), 1);
  entry('m', T.larger, () => resize(3), 1);
  entry('m', T.original, original, 1);
  const info = document.createElement('p'); info.id = 'f'; $('i').append(info);
  if (cfg.login) entry('i', T.login + ' / ' + T.account, () => { session.set('login', 'started'); go(safeUrl(cfg.login, APP.url)); }, 1);
  entry('i', T.original, original, 1);
  setSize();
  $('c').textContent = T.loading;

  // One gesture handler: swipe or tap the sides to turn, tap a link to follow.
  let x0 = 0, y0 = 0;
  $('a').addEventListener('pointerdown', e => { x0 = e.clientX; y0 = e.clientY; });
  $('a').addEventListener('click', e => {
    e.preventDefault();
    const dx = e.clientX - x0, dy = e.clientY - y0;
    if (Math.abs(dx) > 60 * scale() && Math.abs(dx) > Math.abs(dy)) return turn(dx < 0 ? 1 : -1);
    // The outer edges always turn the page, even next to or on a link.
    const edge = 96 * scale(), a = e.target.closest('a');
    if (a && e.clientX > edge && e.clientX < width - edge) return go(a.href);
    turn(e.clientX < width / 3 ? -1 : 1);
  });
  addEventListener('keydown', e => {
    if (!host.isConnected) return;
    if (['ArrowRight', 'PageDown', ' '].includes(e.key)) turn(1);
    if (['ArrowLeft', 'PageUp'].includes(e.key)) turn(-1);
  });
}

function account() {
  const is = loggedIn(), nav = performance.getEntriesByType('navigation')[0];
  $('u').firstChild.innerHTML = ICONS[is ? 'in' : 'out'];
  const sec = ms => (ms / 1000).toFixed(1).replace('.', cfg.lang === 'de' ? ',' : '.') + ' s';
  $('f').textContent = (is === null ? T.account + ': ?' : is ? T.loggedIn : T.loggedOut) +
    (firstText ? `\n${T.time} ${sec(firstText)}` + (nav?.responseStart ? ` (${T.server} ${sec(nav.responseStart)})` : '') : '');
}

const original = () => { if (!cfg.scripts) return setMode('original'); session.set('mode', 'original'); loading(); location.reload(); };
function loading() { $('c').textContent = T.loading; keys = []; place(0); $('n').textContent = ''; }
const go = url => { if (url) { loading(); location.href = url; } };

function setSize() {
  $('v').style.setProperty('--size', store.get('size', 38) * scale() + 'px');
}
function resize(d) {
  const at = page / Math.max(1, pages);
  store.set('size', Math.min(62, Math.max(26, store.get('size', 38) + d)));
  setSize(); layout(); place(Math.round(at * pages));
}
function layout() {
  const box = $('p'), c = $('c'), w = box.clientWidth, max = box.clientHeight * .6;
  for (const i of c.querySelectorAll('figure img')) {
    const h = Math.min(max, w / i.dataset.r);
    i.style.height = h + 'px'; i.style.width = h * i.dataset.r + 'px';
  }
  c.style.columnWidth = w + 'px';
  pages = Math.max(1, Math.round((c.scrollWidth + GAP * scale()) / (w + GAP * scale())));
  place(page);
}
function place(n) {
  const step = $('p').clientWidth + GAP * scale();
  page = Math.min(pages - 1, Math.max(0, n));
  $('c').style.transform = `translateX(${-page * step}px)`;
  $('n').textContent = `${page + 1} / ${pages}${document.readyState === 'loading' ? '+' : ''}`;
  $('tback').className = page > 0 ? '' : 'off';
  $('tnext').className = page < pages - 1 ? '' : 'off';
  // Fetch pictures for this page and the next one only.
  for (const i of $('c').querySelectorAll('img:not([src])')) {
    if (i.offsetLeft < (page + 2) * step - 1) { if (page === 0) i.fetchPriority = 'high'; i.src = i.dataset.u; }
  }
}
function turn(d) { place(page + d); session.set('page ' + here, page); }

// Keep what is already on screen and add only what is new, so that the page
// being read does not change or flicker while the rest arrives.
let keys = [];
function show(result) {
  const c = $('c'), fresh = [...result.body.childNodes], names = fresh.map(x => x.outerHTML);
  let same = 0;
  while (same < keys.length && same < names.length && keys[same] === names[same]) same++;
  if (!same) c.textContent = '';
  while (c.childNodes.length > same) c.lastChild.remove();
  c.append(...fresh.slice(same));
  keys = names;
  for (const f of fresh.slice(same)) for (const i of f.querySelectorAll('img')) {
    i.addEventListener('load', () => {
      const r = i.naturalWidth / i.naturalHeight;
      if (i.closest('figure') && r && Math.abs(r / i.dataset.r - 1) > .03) { i.dataset.r = r; layout(); }
    });
    i.addEventListener('error', () => { (i.closest('figure') || i).remove(); layout(); });
  }
  if (!shown) { page = +session.get('page ' + here) || 0; if (!firstText) { firstText = performance.now(); performance.mark('th-text'); } }
  const wanted = Math.max(page, shown ? 0 : page);
  shown = { kind: result.kind, size: result.size, restored: !!result.restored };
  pages = Infinity; page = wanted;
  $('v').classList.toggle('list', result.kind === 'list');
  layout();
  if (result.items && !result.restored) session.set('list ' + here, JSON.stringify(result.items));
}

// ---------------------------------------------------------------- start

// The page stays in place underneath. Without display the browser does not even
// work out its styles, which alone takes this processor about four seconds.
const hide = document.createElement('style');
hide.textContent = 'html{overflow:hidden!important}body{display:none!important}';
const began = Date.now();
let floating, timer = 0, cost = 0, last = 0;

const passwordField = () => [...document.querySelectorAll('input[type="password"]')].some(styled);

function cover(on) {
  if (!on) { hide.remove(); host?.remove(); return; }
  if (!host) build();
  if (!hide.isConnected || !host.isConnected) document.documentElement.append(hide, host);
}

// True once the browser has read past this element, so its text is complete.
function complete(el) {
  if (document.readyState !== 'loading') return true;
  for (; el && el !== document.body; el = el.parentElement) if (el.nextElementSibling) return true;
  return false;
}

function update() {
  if (session.get('mode') === 'original' || !document.body) return;
  const busy = document.readyState === 'loading';
  if (session.get('login')) {
    // On the way through the login: leave its pages as they are.
    if (busy) return;
    if (passwordField()) { session.set('login', 'form'); shown = null; cover(false); return; }
    // Logged in: sites often end on an account page, so go back to reading.
    if (session.get('login') === 'form') { session.set('login', ''); location.href = APP.url; return; }
  }
  const r = read();
  if (!r && !busy && !shown && passwordField()) { cover(false); return; }
  if (r) {
    // Start as soon as the first page is full; the rest is added later.
    const enough = r.kind === 'article' ? r.size > 1000 || complete(articleRoot()) : r.size >= 6 || !busy;
    const better = !shown || shown.restored || (r.kind === shown.kind ? r.size > shown.size : r.kind === 'article');
    // Some sites rebuild the document and drop our view with it.
    if (enough && (better || !host?.isConnected)) { cover(true); show(r); if (!busy) account(); }
    // Locked although logged in: the site may add the full text with a script.
    // Load this page once more with nothing left out.
    if (locked && !busy && cfg.scripts && !session.get('whole ' + here) && loggedIn()) {
      session.set('whole ' + here, '1');
      location.reload();
    }
    if (enough || shown) return;
  }
  if (shown) {
    if (shown.restored && document.readyState === 'complete') { shown = null; cover(false); return; }
    if (!host.isConnected) cover(true);
    return;
  }
  // A real page is arriving, but its text is not there yet: show "Loading"
  // instead of the bare page. Pages without content (such as a browser check)
  // and pages that never become readable are left alone.
  const real = document.querySelector('h1,h2,article,main,header nav');
  cover(!!real && Date.now() - began < 20000);
}

function run() {
  clearTimeout(timer); timer = 0;
  const t = performance.now(), size = shown?.size;
  update();
  if (shown && document.readyState !== 'loading') quiet = shown.size === size ? quiet + 1 : 0;
  last = performance.now();
  cost = last - t;
  if (!shown && Date.now() - began < 25000) schedule();
}
let quiet = 0;
function schedule() {
  // At once until there is text, but for at most a third of the time. Once the
  // page is parsed, sites go on changing things for a minute that are not text:
  // look only every few seconds, and stop when nothing new came three times.
  if (shown && !host.isConnected) cover(true);   // the site replaced its document
  if (quiet > 2) return;
  const parsed = document.readyState !== 'loading';
  const pause = Math.max(!shown ? 120 : parsed ? 4000 : 900, cost * (shown ? 6 : 2)), since = performance.now() - last;
  if (!shown && document.body && since > pause) return run();
  if (!timer) timer = setTimeout(run, Math.max(30, pause - since));
}

function setMode(mode) {
  session.set('mode', mode);
  shown = null; keys = []; quiet = 0;
  if (mode === 'reader') { floating?.remove(); update(); return; }
  cover(false);
  floating = document.createElement('div');
  const r = floating.attachShadow({ mode: 'closed' }), b = document.createElement('button');
  b.textContent = T.reader;
  const k = scale();
  b.style.cssText = `position:fixed;right:${24 * k}px;bottom:${24 * k}px;z-index:2147483647;font:${34 * k}px sans-serif;` +
                    `padding:${18 * k}px ${34 * k}px;background:#fff;color:#000;border:${3 * k}px solid #000;border-radius:${14 * k}px`;
  b.onclick = () => { if (!cfg.scripts) return setMode('reader'); session.set('mode', 'reader'); location.reload(); };
  r.append(b); document.documentElement.append(floating);
}

// The reading view needs the text, not the site's extras (videos, push
// messages, statistics, ...), which keep this processor busy for a minute. With
// "scripts" in the manifest only those addresses may run scripts here. Login
// pages and the original page are not affected.
function trim() {
  if (!cfg.scripts || session.get('whole ' + here) || session.get('login') || (cfg.login && location.href.startsWith(safeUrl(cfg.login, APP.url)))) return;
  const add = () => {
    if (!document.head) return false;
    const m = document.createElement('meta');
    m.httpEquiv = 'Content-Security-Policy';
    m.content = `script-src 'unsafe-inline' 'unsafe-eval' blob: ${cfg.scripts.join(' ')}; frame-src ${(cfg.frames || ["'none'"]).join(' ')}; media-src 'none'`;
    document.head.prepend(m);
    return true;
  };
  if (!add()) new MutationObserver((_, o) => { if (add()) o.disconnect(); }).observe(document, { childList: true, subtree: true });
}

function start() {
  if (session.get('mode') === 'original') {
    const wait = () => document.body ? setMode('original') : setTimeout(wait, 200);
    return wait();
  }
  trim();
  // Going back to a list: show it at once, as it was, while the site loads.
  const list = performance.getEntriesByType('navigation')[0]?.type === 'back_forward' && session.get('list ' + here);
  if (list) try { cover(true); show({ ...listView(JSON.parse(list)), restored: true }); } catch { shown = null; cover(false); }
  schedule();
}
if (document.documentElement) start();
else new MutationObserver((_, o) => { if (document.documentElement) { o.disconnect(); start(); } }).observe(document, { childList: true });
// Sites add text after loading, so look again whenever the page changes.
new MutationObserver(schedule).observe(document, { childList: true, subtree: true });
document.addEventListener('readystatechange', () => { schedule(); if (shown) place(page); });
// A page kept in memory comes back as it was left, which is "Loading".
addEventListener('pageshow', e => { if (e.persisted) { shown = null; keys = []; quiet = 0; run(); } });
addEventListener('resize', () => {
  if (innerWidth === width) return;
  width = innerWidth;
  if (host?.isConnected) { root.querySelector('style').textContent = css(); setSize(); layout(); }
});
})();
