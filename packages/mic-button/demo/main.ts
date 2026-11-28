import {
  MIC_PRESETS,
  MIC_PRESET_NAMES,
  MIC_STATES,
  MIC_VISUALS,
  SPECS,
  OPTION_KEYS,
  attributeName,
  defineParlanceMic,
  resolveStyle,
  toAttributes,
  toCssProperties,
  toJsOptions,
  type MicLevel,
  type MicPresetName,
  type MicState,
  type MicToggleEvent,
  type MicStyle,
  type MicVisual,
  type OptionKey,
  type ParlanceMicElement,
} from '../src/index';
import { LiveMic } from './live';
import { SpeechSim } from './sim';

defineParlanceMic();

const PRESET_INFO: Record<MicPresetName, string> = {
  default: "Today's ribbon look: gradient surface, soft shadow and glow, strands.",
  flat: 'One flat colour. No shadow, no glow, no gradients anywhere.',
  mono: 'Greyscale with a thin line. Error keeps its colour so the state stays legible.',
  outline: 'Transparent surface with a 1 px border. Icon and visual only.',
  glass: 'Translucent surface with a soft glow.',
  neon: 'Dark surface, strong glow, two-colour gradient.',
  compact: 'Short stretch with bars, for dense toolbars.',
};

const VISUAL_INFO: Record<MicVisual, string> = {
  strands: 'Three flowing layers, one per band group. The original ribbon.',
  bars: 'The eight bands interpolated to the bar count, centred on the midline.',
  line: 'One continuous oscilloscope-like trace that scrolls away from the mic.',
  dots: 'Dots emitted at the mic and carried away, sized and faded by loudness.',
  history: 'Voice-memo scroll: columns enter at the mic and fade as they leave.',
  meter: 'Segmented level meter with a peak-hold marker.',
};

const ICON_SEND = `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 19V5M6 11l6-6 6 6"/></svg>`;
const ICON_ATTACH = `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path d="M20 11.5 12.1 19.4a5 5 0 0 1-7.1-7.1l8.3-8.3a3.3 3.3 0 0 1 4.7 4.7l-8.2 8.2a1.7 1.7 0 0 1-2.4-2.4l7.4-7.4"/></svg>`;

const $ = <T extends HTMLElement>(sel: string) => document.querySelector(sel) as T;
const el = <K extends keyof HTMLElementTagNameMap>(tag: K, cls?: string, text?: string) => {
  const n = document.createElement(tag);
  if (cls) n.className = cls;
  if (text !== undefined) n.textContent = text;
  return n;
};

/** Every mic that follows the simulated session (state and level). */
const driven: ParlanceMicElement[] = [];
/** Matrix mics: fixed state, level only. */
const fixed: ParlanceMicElement[] = [];
/** Playground mics: JS options from the controls. */

function mic(attrs: Record<string, string>, label: string): ParlanceMicElement {
  const m = document.createElement('parlance-mic') as ParlanceMicElement;
  for (const [k, v] of Object.entries(attrs)) m.setAttribute(k, v);
  m.label = label;
  return m;
}

// ------------------------------------------------------------ presets
const presetGrid = $('#preset-grid');
for (const name of MIC_PRESET_NAMES) {
  const card = el('article', 'preset');
  card.setAttribute('aria-labelledby', `p-${name}`);
  const head = el('header');
  head.append(el('h3', '', name), el('p', 'preset-desc', PRESET_INFO[name]));
  card.append(head);

  const composer = el('div', 'composer');
  composer.innerHTML = `<span class="icon-btn" aria-hidden="true">${ICON_ATTACH}</span><span class="field">Reply in <b>#launch-review</b>&hellip;</span><span class="slot"></span><span class="send" aria-hidden="true">${ICON_SEND}</span>`;
  const m = mic({ preset: name }, `Dictate (${name})`);
  composer.querySelector('.slot')!.append(m);
  driven.push(m);
  card.append(composer);

  const snip = el('div', 'snipline');
  const code = el('code', '', `<parlance-mic preset="${name}"></parlance-mic>`);
  const copy = el('button', 'copy', 'Copy');
  copy.type = 'button';
  copy.dataset.text = `<parlance-mic preset="${name}"></parlance-mic>`;
  snip.append(code, copy);
  card.append(snip);
  presetGrid.append(card);
}

// ------------------------------------------------------------ visuals matrix
const matrix = $('#matrix');
matrix.append(el('div', 'mh'));
for (const s of MIC_STATES) matrix.append(el('div', 'mh', s));
for (const v of MIC_VISUALS) {
  const rh = el('div', 'rh');
  rh.append(el('b', '', v), el('span', 'rh-desc', VISUAL_INFO[v]));
  matrix.append(rh);
  for (const s of MIC_STATES) {
    const cell = el('div', 'cell');
    const m = mic({ visual: v, expand: 'end' }, `${v}, ${s}`);
    m.state = s;
    fixed.push(m);
    cell.append(m);
    matrix.append(cell);
  }
}

// ------------------------------------------------------------ playground
/** The JS layer the controls write. Starts at a 64 px mic so the stage reads well. */
const pg: MicStyle = { size: 64 };
let playPreset: MicPresetName = 'default';
const stageHero = $('#stage-hero');
const stageSlot = $('#stage-slot');
const heroMic = mic({}, 'Dictate (playground)');
stageHero.append(heroMic);
const slotMic = mic({}, 'Dictate (playground, composer)');
stageSlot.append(slotMic);
driven.push(heroMic, slotMic);

type Row = { key: OptionKey; read: () => void };
const rows: Row[] = [];
const controls = $('#controls');

const GROUP_ORDER = ['Colour', 'Surface', 'Geometry', 'Visual', 'Motion'] as const;

function stepFor(s: (typeof SPECS)[OptionKey]): string {
  if (s.kind !== 'number') return '1';
  if (s.int) return '1';
  return String(s.max - s.min <= 12 ? 0.05 : 1);
}

function buildControls() {
  // Preset first: it sits below every control.
  const presetRow = el('label', 'ctl');
  const presetSel = el('select');
  presetSel.name = 'preset';
  for (const n of MIC_PRESET_NAMES) presetSel.append(new Option(n, n, false, n === playPreset));
  presetSel.addEventListener('change', () => {
    playPreset = presetSel.value as MicPresetName;
    refreshPlayground();
  });
  presetRow.append(el('span', 'ctl-name', 'preset'), presetSel);
  const pg0 = el('fieldset', 'ctl-group');
  pg0.append(el('legend', '', 'Start from'), presetRow);
  controls.append(pg0);

  for (const group of GROUP_ORDER) {
    const fs = el('fieldset', 'ctl-group');
    fs.append(el('legend', '', group));
    for (const key of OPTION_KEYS) {
      const spec = SPECS[key];
      if (spec.group !== group) continue;
      const row = el('label', 'ctl');
      row.title = spec.doc;
      const name = el('span', 'ctl-name', key);
      if (attributeName(key) !== key) name.append(el('span', 'ctl-attr', attributeName(key)));
      row.append(name);
      if (spec.kind === 'enum') {
        const sel = el('select');
        for (const v of spec.values) sel.append(new Option(v, v));
        sel.addEventListener('change', () => {
          pg[key] = sel.value as never;
          refreshPlayground();
        });
        rows.push({
          key,
          read: () => (sel.value = String(resolved()[key])),
        });
        row.append(sel);
      } else if (spec.kind === 'bool') {
        const cb = el('input');
        cb.type = 'checkbox';
        cb.addEventListener('change', () => {
          pg[key] = cb.checked as never;
          refreshPlayground();
        });
        rows.push({ key, read: () => (cb.checked = !!resolved()[key]) });
        row.append(cb);
      } else if (spec.kind === 'number') {
        const wrap = el('span', 'range');
        const r = el('input');
        r.type = 'range';
        r.min = String(spec.min);
        r.max = String(spec.max);
        r.step = stepFor(spec);
        const out = el('output');
        r.addEventListener('input', () => {
          const n = spec.int ? Math.round(Number(r.value)) : Number(r.value);
          pg[key] = n as never;
          out.textContent = String(n);
          refreshPlayground(false);
        });
        rows.push({
          key,
          read: () => {
            const v = Number(resolved()[key]);
            r.value = String(v);
            out.textContent = spec.int ? String(Math.round(v)) : v.toFixed(2).replace(/\.?0+$/, '') || '0';
          },
        });
        wrap.append(r, out);
        row.append(wrap);
      } else {
        // Colour: an override switch plus a picker. Unset = theme palette.
        const sw = el('input');
        sw.type = 'checkbox';
        sw.title = 'Override the theme colour';
        const pick = el('input');
        pick.type = 'color';
        pick.addEventListener('input', () => {
          pg[key] = pick.value as never;
          refreshPlayground(false);
        });
        sw.addEventListener('change', () => {
          if (sw.checked) pg[key] = (pick.value || '#4b55f2') as never;
          else delete pg[key];
          refreshPlayground();
        });
        rows.push({
          key,
          read: () => {
            const v = resolved()[key];
            sw.checked = v !== undefined;
            pick.disabled = !sw.checked;
            if (typeof v === 'string' && /^#[0-9a-f]{6}$/i.test(v)) pick.value = v;
          },
        });
        const tail = el('span', 'ctl-tail');
        tail.append(sw, pick);
        row.append(tail);
      }
      fs.append(row);
    }
    controls.append(fs);
  }
  const reset = el('button', 'reset', 'Reset to defaults');
  reset.type = 'button';
  reset.addEventListener('click', () => {
    for (const k of Object.keys(pg)) delete pg[k as OptionKey];
    pg.size = 64;
    playPreset = 'default';
    presetSel.value = 'default';
    refreshPlayground();
  });
  controls.append(reset);
}

/** Resolved values for the controls (preset + overrides), so the controls show what you see. */
const resolved = () => resolveStyle({ js: pg, preset: MIC_PRESETS[playPreset] });

function refreshPlayground(syncControls = true) {
  heroMic.preset = playPreset;
  heroMic.options = { ...pg };
  slotMic.preset = playPreset;
  slotMic.options = { ...pg, size: 40 };
  const style = { ...pg };
  $('#snip-html').textContent = `<parlance-mic${playPreset === 'default' ? '' : ` preset="${playPreset}"`}${
    toAttributes(style) ? ` ${toAttributes(style)}` : ''
  }></parlance-mic>`;
  const css = toCssProperties(style);
  $('#snip-css').textContent = `${playPreset === 'default' ? '' : `/* set preset="${playPreset}" on the element; presets are not CSS */\n`}${
    css ? `parlance-mic {\n  ${css.split('\n').join('\n  ')}\n}` : '/* defaults: no custom properties needed */'
  }`;
  $('#snip-js').textContent = `${
    playPreset === 'default' ? '' : `el.preset = '${playPreset}';\n`
  }el.options = ${toJsOptions(style)};`;
  if (syncControls) for (const r of rows) r.read();
  (controls.querySelector('select[name="preset"]') as HTMLSelectElement).value = playPreset;
}

buildControls();
refreshPlayground();

// ------------------------------------------------------------ copy buttons
document.addEventListener('click', async (e) => {
  const b = (e.target as HTMLElement).closest('button.copy') as HTMLButtonElement | null;
  if (!b) return;
  const text = b.dataset.text ?? document.getElementById(b.dataset.copy ?? '')?.textContent ?? '';
  try {
    await navigator.clipboard.writeText(text);
    b.textContent = 'Copied';
  } catch {
    b.textContent = 'Select to copy';
  }
  setTimeout(() => (b.textContent = 'Copy'), 1400);
});

// ------------------------------------------------------------ session model
type Forced = MicState | 'auto';
let forced: Forced = 'auto';
let sessionOn = false;
let finalizingUntil = 0;
let current: MicState = 'idle';

const sim = new SpeechSim();
const live = new LiveMic();
let useLive = false;
let rate = 60;

function sessionState(now: number): MicState {
  if (forced !== 'auto') return forced;
  if (finalizingUntil > now) return 'finalizing';
  if (!sessionOn) return 'idle';
  const lvl = useLive ? live.level : sim.level;
  return lvl.speechProb > 0.5 ? 'speech' : 'listening';
}

/** `detail.on`: the click asks to start (idle or error) or to stop (listening, speech, finalizing). */
function onToggle(e: MicToggleEvent) {
  if (forced !== 'auto') setForced('auto');
  const now = performance.now();
  if (!e.detail.on) {
    if (sessionOn) {
      sessionOn = false;
      finalizingUntil = now + 700 + Math.random() * 900;
    }
  } else if (finalizingUntil <= now) {
    sessionOn = true;
  }
}
// `toggle` does not bubble: listen on each mic that drives the session.
for (const m of driven) m.addEventListener('toggle', onToggle);

// ------------------------------------------------------------ feed loop
const meterBars = $('#meter-bars');
const bars: HTMLElement[] = [];
for (let i = 0; i < 8; i++) bars.push(meterBars.appendChild(document.createElement('i')));
const roState = $('#ro-state');
const roRms = $('#ro-rms');
const roProb = $('#ro-prob');

let lastFeed = performance.now();
function feed(now: number) {
  const dt = (now - lastFeed) / 1000;
  lastFeed = now;
  const level: MicLevel = useLive && live.running ? live.step(dt) : sim.step(dt);
  const st = sessionState(now);
  if (st !== current) {
    current = st;
    for (const m of driven) m.state = st;
    roState.textContent = st;
  }
  for (const m of driven) m.setLevel(level);
  for (const m of fixed) m.setLevel(level);
  for (let i = 0; i < 8; i++) bars[i].style.transform = `scaleY(${Math.max(0.05, level.bands[i]).toFixed(3)})`;
  roRms.textContent = level.rms.toFixed(2);
  roProb.textContent = level.speechProb.toFixed(2);
}

let timer = 0;
let raf = 0;
function schedule() {
  clearInterval(timer);
  cancelAnimationFrame(raf);
  if (rate >= 60) {
    const loop = (t: number) => {
      feed(t);
      raf = requestAnimationFrame(loop);
    };
    raf = requestAnimationFrame(loop);
  } else {
    timer = window.setInterval(() => feed(performance.now()), 1000 / rate);
  }
}
schedule();
setTimeout(() => {
  if (forced === 'auto' && !sessionOn) sessionOn = true;
}, 900);

// ------------------------------------------------------------ controls
function segment(id: string, attr: string, onPick: (v: string) => void) {
  const seg = $(id);
  seg.addEventListener('click', (e) => {
    const b = (e.target as HTMLElement).closest('button');
    if (!b || !seg.contains(b)) return;
    const v = b.getAttribute(attr)!;
    seg.querySelectorAll('button').forEach((x) => x.setAttribute('aria-pressed', String(x === b)));
    onPick(v);
  });
}
function setForced(v: Forced) {
  forced = v;
  $('#state-seg').querySelectorAll('button').forEach((x) => x.setAttribute('aria-pressed', String(x.dataset.state === v)));
}
segment('#state-seg', 'data-state', (v) => {
  forced = v as Forced;
  if (v === 'auto') sessionOn = true;
});
segment('#rate-seg', 'data-rate', (v) => {
  rate = Number(v);
  schedule();
});
segment('#theme-seg', 'data-theme', (v) => {
  const root = document.documentElement;
  if (v === 'auto') delete root.dataset.theme;
  else root.dataset.theme = v;
  for (const m of [...driven, ...fixed]) {
    if (v === 'auto') m.removeAttribute('theme');
    else m.setAttribute('theme', v);
  }
});
segment('#motion-seg', 'data-motion', (v) => {
  for (const m of [...driven, ...fixed]) m.setAttribute('motion', v);
});
segment('#src-seg', 'data-src', async (v) => {
  const note = $('#mic-note');
  if (v === 'mic') {
    try {
      if (!live.running) await live.start();
      useLive = true;
      note.textContent = 'Microphone: Web Audio AnalyserNode -> 8 log bands, rms, peak, speech heuristic (demo only).';
    } catch (err) {
      useLive = false;
      note.textContent = `Microphone unavailable (${(err as Error).name || 'error'}); staying on the simulator.`;
      $('#src-seg').querySelectorAll('button').forEach((x) => x.setAttribute('aria-pressed', String(x.dataset.src === 'sim')));
    }
  } else {
    useLive = false;
    live.stop();
    note.textContent = '';
  }
});

