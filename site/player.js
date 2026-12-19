/*
 * Plays the recorded terminal sessions of casts/ on the drawn Tab5.
 *
 * Draws what the Tab5 would, pixel by pixel: the same glyphs (fonts/, cut from
 * main/fonts/ by build.py), and the same steps as main/render.c and the status
 * bar of main/screen.c. test/host_test.c describes the recordings.
 *
 * Until the first picture is drawn the page keeps its still, and it goes back
 * to it if anything fails to load. Files are data: they only become pixels.
 *
 * Plain JavaScript without libraries, loaded by site/index.html; build.py
 * copies it into _site/ with the recordings (made by site/demo/record.sh).
 * Every pixel is computed here into one ImageData and then copied to the
 * canvas, much as the Tab5 writes its frame buffer.
 */
'use strict';

(() => {
  const W = 1280, H = 720;
  const FONTS = ['10x20', '12x24', '16x32']; // small to large, as Ctrl+Alt and - or + step
  const START_MS = 200; // a program's empty first moment would only flash
  const BOLD = 1, UNDERLINE = 2, STRIKE = 4; // CELL_* in main/term.h
  const BLOCK = 1, LINE = 2, BAR = 3;        // cursor shapes

  const box = document.getElementById('player');
  const keys = document.getElementById('player-keys');
  const words = document.getElementById('player-words');
  const pauseKey = document.getElementById('player-pause');
  const still = [...box.children];
  const canvas = document.createElement('canvas');
  canvas.width = W;
  canvas.height = H;
  canvas.setAttribute('role', 'img');
  const ctx = canvas.getContext('2d', { alpha: false });

  /* ---- Colours ----------------------------------------------------------- */
  // The panel has 5, 6 and 5 bits per colour. Mixing in those, not in 8 bits,
  // is what makes the pixels come out equal.
  const to565 = (hex) => { // as rgb565() in main/term.c
    const c = parseInt(hex.slice(1), 16);
    return c >> 8 & 0xf800 | c >> 5 & 0x07e0 | c >> 3 & 0x001f;
  };
  // One canvas pixel as a 32-bit number: every browser's machine is little-endian.
  const pixel = (v) => (0xff000000 | ((v & 31) * 255 / 31 | 0) << 16
    | ((v >> 5 & 63) * 255 / 63 | 0) << 8 | ((v >> 11) * 255 / 31 | 0)) >>> 0;

  const blends = new Map();
  function blend(fg, bg) { // 16 steps from bg to fg, as blend_table()
    const key = fg * 65536 + bg;
    let t = blends.get(key);
    if (!t) {
      const mix = (f, b, a) => Math.floor((f * a + b * (15 - a) + 7) / 15);
      t = Uint32Array.from({ length: 16 }, (_, a) => pixel(mix(fg >> 11, bg >> 11, a) << 11
        | mix(fg >> 5 & 63, bg >> 5 & 63, a) << 5 | mix(fg & 31, bg & 31, a)));
      blends.set(key, t);
    }
    return t;
  }

  /* ---- Drawing ----------------------------------------------------------- */
  const image = new ImageData(W, H);
  const px = new Uint32Array(image.data.buffer);

  function fill(x, y, w, h, color) {
    const p = pixel(color);
    for (let j = y; j < y + h; j++) px.fill(p, j * W + x, j * W + x + w);
  }

  // One character cell c ({ ch, fg, bg, attr }) at pixel x, y in font f, as
  // render_cell() in main/render.c draws it. cursor: 0 or one of the shapes.
  function drawCell(f, x, y, c, cursor) {
    const [fg, bg] = cursor === BLOCK ? [c.bg, c.fg] : [c.fg, c.bg];
    // Double width needs no rule of its own: the left cell has the character,
    // the right one a space, and nearly all of them are missing in the font.
    const g = c.ch === ' ' || c.ch === '\u00a0' ? null
      : c.attr & BOLD && f.bold.get(c.ch) || f.regular.get(c.ch) || f.regular.get('\ufffd');
    if (!g) {
      fill(x, y, f.w, f.h, bg);
    } else {
      const t = blend(fg, bg), stride = (f.h + 1) >> 1;
      for (let gx = 0; gx < f.w; gx++) { // glyphs are stored by column
        for (let gy = 0; gy < f.h; gy++) {
          const two = g[gx * stride + (gy >> 1)];
          px[(y + gy) * W + x + gx] = t[gy & 1 ? two >> 4 : two & 15];
        }
      }
    }
    const line = (f.h >> 4) + 1;
    if (c.attr & UNDERLINE) fill(x, y + f.h - line - 1, f.w, line, fg);
    if (c.attr & STRIKE) fill(x, y + (f.h >> 1), f.w, line, fg);
    if (cursor === LINE) fill(x, y + f.h - 3, f.w, 3, c.fg);
    if (cursor === BAR) fill(x, y, 2, f.h, c.fg);
  }

  // The last row, as build_status() lays it out. An example, not a recording.
  function drawStatus(f, x0, cols) {
    const bg = to565('#1c2833'), y = H - f.h;
    const put = (col, text, color) => [...text].forEach((ch, i) =>
      drawCell(f, x0 + (col + i) * f.w, y, { ch, fg: to565(color), bg, attr: 0 }, 0));
    fill(x0, y, cols * f.w, f.h, bg);
    put(1, 'ssh me@pc.local', '#ff7043');
    put(cols - 11, 'VPN', '#6fd88b');
    put(cols - 6, '12:00', '#ffffff');
  }

  /* ---- Files --------------------------------------------------------------- */
  const loaded = new Map();
  function load(url, read) { // each file once
    if (!loaded.has(url)) {
      loaded.set(url, fetch(url).then((r) => {
        if (!r.ok) throw new Error(`${url}: ${r.status}`);
        return read(r);
      }));
    }
    return loaded.get(url);
  }

  // The glyph tables of one font: { w, h, regular, bold }, each a Map from
  // character to its bytes. build.py deflated the file, so it is inflated first.
  async function readFont(response) { // format: tools/make_term_font.py, deflated
    const plain = response.body.pipeThrough(new DecompressionStream('deflate'));
    const d = new DataView(await new Response(plain).arrayBuffer());
    const [w, h, nreg, nbold] = [8, 10, 12, 14].map((at) => d.getUint16(at, true));
    const size = w * ((h + 1) >> 1), glyphs = 16 + 2 * (nreg + nbold);
    const table = (from, n) => new Map(Array.from({ length: n }, (_, i) => [
      String.fromCharCode(d.getUint16(16 + 2 * (from + i), true)),
      new Uint8Array(d.buffer, glyphs + (from + i) * size, size)]));
    return { w, h, regular: table(0, nreg), bold: table(nreg, nbold) };
  }

  /* ---- Playing --------------------------------------------------------------- */
  const reduced = matchMedia('(prefers-reduced-motion: reduce)');
  const want = { scene: 'vim', size: 1 }; // what the buttons say
  let show = null; // what is on the canvas: { scene, cast, font, x0, colors, cells, at, next }
  let paused = reduced.matches, inView = false, timer = 0;

  // Draws frame show.next: only the cells that changed, as the Tab5 does.
  function step() {
    const { cast, font: f, x0, colors, cells } = show;
    const [, cursor, runs] = cast.frames[show.next++];
    const changed = new Set();
    for (const [row, col, text, fg, bg, attr] of runs) {
      let i = row * cast.cols + col;
      for (const ch of text) { // by code point, one per cell
        cells[i] = { ch, fg: colors[fg], bg: colors[bg], attr };
        changed.add(i++);
      }
    }
    const at = cursor ? cursor[0] * cast.cols + cursor[1] : -1;
    changed.add(show.at).add(at); // the old cursor goes, the new one comes
    show.at = at;
    let top = H, bottom = 0;
    for (const i of changed) {
      if (!cells[i]) continue; // -1: no cursor
      const y = Math.floor(i / cast.cols) * f.h;
      drawCell(f, x0 + i % cast.cols * f.w, y, cells[i], i === at ? cursor[2] : 0);
      top = Math.min(top, y);
      bottom = Math.max(bottom, y + f.h);
    }
    return [top, bottom];
  }

  function seek(ms) { // the picture at that time; the first frame has every cell
    show.next = 0;
    do step(); while (show.next < show.cast.frames.length && show.cast.frames[show.next][0] <= ms);
    ctx.putImageData(image, 0, 0);
  }

  const now = () => show.cast.frames[show.next - 1][0];
  const atEnd = () => show.next === show.cast.frames.length;

  function tick() {
    if (atEnd()) {
      seek(START_MS);
    } else {
      const [top, bottom] = step();
      if (bottom > top) ctx.putImageData(image, 0, 0, 0, top, W, bottom - top);
    }
    run();
  }

  // A timer for the next change, not a callback per screen refresh: there are
  // only a few changes a second. No timer at all while nobody can see it.
  function run() {
    clearTimeout(timer);
    if (!show || paused || !inView || document.hidden) return;
    timer = setTimeout(tick, (atEnd() ? show.cast.ms : show.cast.frames[show.next][0]) - now());
  }

  function label() {
    for (const b of keys.querySelectorAll('[data-scene]')) b.setAttribute('aria-pressed', b.dataset.scene === want.scene);
    // Not "disabled": that would take the focus away from under a keyboard user.
    for (const b of keys.querySelectorAll('[data-font]')) b.setAttribute('aria-disabled', !FONTS[want.size + Number(b.dataset.font)]);
    pauseKey.setAttribute('aria-pressed', paused);
  }

  // Loads what the buttons say and shows it, from the same moment if only the
  // font changed. Without motion: the last frame, which is a full picture.
  async function change() {
    const { scene, size } = want;
    label();
    try {
      const [cast, font] = await Promise.all([
        load(`casts/${scene}-${FONTS[size]}.json`, (r) => r.json()),
        load(`fonts/term${FONTS[size]}.bin`, readFont)]);
      if (scene !== want.scene || size !== want.size) return; // another button since
      const same = show && show.scene === scene;
      const ms = same && !atEnd() ? now() : same || paused ? cast.ms : START_MS;
      const x0 = (W - cast.cols * font.w) >> 1;
      show = { scene, cast, font, x0, colors: cast.colors.map(to565), cells: [], at: -1, next: 0 };
      fill(0, 0, W, H, to565('#0b0f14')); // the few pixels that cells don't cover
      drawStatus(font, x0, cast.cols);
      seek(ms);
      canvas.setAttribute('aria-label', `The Tab5's screen with a recorded session: ${scene}`);
      if (!canvas.isConnected) box.replaceChildren(canvas);
      keys.hidden = words.hidden = false;
      run();
    } catch (e) {
      if (scene === want.scene && size === want.size) giveUp(e);
    }
  }

  function giveUp(e) { // back to the still: better than buttons that do nothing
    console.warn('player:', e);
    clearTimeout(timer);
    show = null;
    paused = true;
    keys.hidden = words.hidden = true;
    box.replaceChildren(...still);
  }

  keys.addEventListener('click', (e) => {
    const b = e.target.closest('button');
    if (!b || b.getAttribute('aria-disabled') === 'true') return;
    if (b === pauseKey) {
      paused = !paused;
      if (!paused && atEnd()) seek(START_MS); // at the end nothing would move for seconds
      label();
      run();
    } else {
      if (b.dataset.scene) want.scene = b.dataset.scene;
      else want.size += Number(b.dataset.font);
      change();
    }
  });
  reduced.addEventListener('change', () => {
    if (reduced.matches && show) { paused = true; label(); run(); }
  });
  document.addEventListener('visibilitychange', run);

  // Loads nothing until the drawing is on the screen for the first time.
  let begun = false;
  new IntersectionObserver((entries) => {
    inView = entries.at(-1).isIntersecting;
    if (inView && !begun) { begun = true; change(); }
    run();
  }).observe(box);
})();
