# @parlance/mic-button

Audio-reactive dictation mic button. Zero runtime dependencies, Canvas 2D, ESM.

- `<parlance-mic>` custom element (shadow DOM, inner `<button>`), usable from any framework.
- One family, the **ribbon**: a round button that stretches into a pill while you talk. Six visuals run inside the pill: `strands`, `bars`, `line`, `dots`, `history`, `meter`.
- Every visual property is configurable from JavaScript, HTML attributes or CSS custom properties. Presets bundle them.
- `RibbonRenderer` class for hosts that don't want a custom element.

Demo: `npm run demo -w @parlance/mic-button`, then open http://localhost:5179. It has a gallery of presets, every visual in every state, and a playground that prints the same configuration as HTML, CSS and JS.

## Quick start

```html
<script type="module">
  import '@parlance/mic-button/define'; // registers <parlance-mic>
  const mic = document.querySelector('parlance-mic');
  mic.addEventListener('toggle', () => engine.toggle());
  engine.onState = (s) => (mic.state = s);       // 'idle' | 'listening' | 'speech' | 'finalizing' | 'error' | 'disabled'
  engine.onLevel = (lvl) => mic.setLevel(lvl);   // every frame; cheap, values are copied
</script>

<parlance-mic preset="glass" visual="bars" label="Dictate"></parlance-mic>
```

## Configuring it: three routes, one table

Each option can be set three ways. Precedence, highest first:

1. **JS options**: `el.options = {...}` (replaces the layer) or `el.setOptions({...})` (merges; `undefined` removes a key).
2. **HTML attributes**: kebab-case, e.g. `bar-count="8"`.
3. **CSS custom properties**: `--parlance-mic-<kebab-case>`, inherited from any ancestor.
4. **`preset`**: a bundle, see [Presets](#presets).
5. **Defaults**.

The same configuration, three ways:

```html
<parlance-mic visual="line" accent="#e2552b" line-width="2"></parlance-mic>
```

```css
parlance-mic { --parlance-mic-visual: line; --parlance-mic-accent: #e2552b; --parlance-mic-line-width: 2; }
```

```js
el.options = { visual: 'line', accent: '#e2552b', lineWidth: 2 };
```

Changing any route updates the live element without re-creating it. CSS custom properties are read when the element connects, after any option change, and on `refreshTheme()`. Call `refreshTheme()` if an ancestor's custom properties change without touching the element (for example a theme class).

**Validation.** Numbers are clamped to their range (the table shows it). Unknown enum values and malformed numbers are ignored. Each distinct problem is reported once with `console.warn`. Attribute and option changes never throw.

## Presets

`preset="name"`, or spread the exported `MIC_PRESETS` and override: `el.options = { ...MIC_PRESETS.glass, visual: 'bars' }`.

| preset | what it sets |
| --- | --- |
| `default` | Nothing: today's ribbon look (gradient surface, soft shadow and glow, strands). |
| `flat` | `fill: 'flat'`, `shadow: 0`, `glow: 0`. One colour, no gradients. |
| `mono` | `fill: 'flat'`, `shadow: 0`, `glow: 0`, `accent` and `accent2` grey `#8a8f99`, `visual: 'line'`, `line-width: 1`. The error colour is kept. |
| `outline` | `surface-opacity: 0`, `shadow: 0`, `glow: 0`, `border-width: 1`. A transparent pill with a hairline border. |
| `glass` | `surface-opacity: 0.55`, `shadow: 0.6`, `glow: 0.6`. |
| `neon` | Dark `bg` `#0c0e16`, `fg` `#e8ecff`, `accent` `#ff4fd8`, `accent-2` `#3ff0ff`, `border` `#3ff0ff`, `glow: 1`, `shadow: 0`, `border-width: 1`. |
| `compact` | `stretch: 2.1`, `visual: 'bars'`, `bar-count: 7`, `bar-width: 2.5`, `bar-gap: 2`, `shadow: 0.4`. |

## Visuals

All six share the pill, the disc, the spinner and the states. Each reads the level data in its own way:

| `visual` | what it draws | level data it reads | options it uses |
| --- | --- | --- | --- |
| `strands` | Three flowing ribbons, one per band group. The original look. | bands (low, mid, high) and rms for speed | `speed`, `gain` |
| `bars` | Rounded bars on the midline. | the 8 bands, interpolated to `bar-count` | `bar-count`, `bar-width`, `bar-gap`, `bar-radius`, `gain`, `smoothing`, `mirror` |
| `line` | One continuous oscilloscope-like trace that scrolls away from the mic. | rms envelope with a band-weighted waveform | `line-width`, `smoothing`, `gain`, `speed`, `mirror` |
| `dots` | Dots emitted at the mic and carried away. | rms sets each dot's size and opacity when emitted | `bar-width`, `bar-count` (spacing), `speed`, `mirror` |
| `history` | Voice-memo scroll: columns enter at the mic and fade as they leave. | rms, one column per step | `bar-width`, `bar-gap`, `bar-radius`, `gain`, `speed`, `mirror` |
| `meter` | Segmented level meter with a peak-hold marker. | rms (lit segments), peak (hold marker) | `bar-count` (segments), `bar-gap`, `bar-radius`, `gain`, `speed` |

`mirror: true` (default) is symmetric around the midline; `false` grows from the bottom. `expand: 'center'` draws each visual on both sides of the mic.

## Options

Every option below is available as a JS option, an attribute and a CSS custom property. The tables follow the one source table in `src/options.ts` (`SPECS`), which is also what parses attributes and custom properties. Colour options default to the theme palette.

### Colour

| JS option | Attribute | CSS custom property | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `fill` | `fill` | `--parlance-mic-fill` | `gradient` \| `flat` | `gradient` | Gradient or flat. Flat removes every gradient (surface, visual, spinner, glow). |
| `accent` | `accent` | `--parlance-mic-accent` | CSS colour | theme | Primary accent. Unset: theme palette. |
| `accent2` | `accent-2` | `--parlance-mic-accent-2` | CSS colour | theme | Secondary accent for two-colour visuals (ignored when flat). Unset: theme palette. |
| `bg` | `bg` | `--parlance-mic-bg` | CSS colour | theme | Surface colour. Unset: theme palette. |
| `fg` | `fg` | `--parlance-mic-fg` | CSS colour | theme | Icon and idle hairline colour. Unset: theme palette. |
| `onAccent` | `on-accent` | `--parlance-mic-on-accent` | CSS colour | theme | Icon colour on the active disc. Unset: theme palette. |
| `error` | `error` | `--parlance-mic-error` | CSS colour | theme | Error colour. Unset: theme palette. |
| `border` | `border` | `--parlance-mic-border` | CSS colour | theme | Border colour. Unset: faint tint of fg. |
| `listeningAccent` | `listening-accent` | `--parlance-mic-listening-accent` | CSS colour | theme | Accent while listening. Unset: accent. |
| `speechAccent` | `speech-accent` | `--parlance-mic-speech-accent` | CSS colour | theme | Accent while speech is detected. Unset: accent. |
| `finalizingAccent` | `finalizing-accent` | `--parlance-mic-finalizing-accent` | CSS colour | theme | Accent while finalizing. Unset: accent. |
| `surfaceOpacity` | `surface-opacity` | `--parlance-mic-surface-opacity` | number 0..1 | 1 | Surface opacity. 0 is a ghost pill (border and icon only). |

### Surface

| JS option | Attribute | CSS custom property | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `shadow` | `shadow` | `--parlance-mic-shadow` | number 0..1 | 1 | Drop shadow strength. 0 is none. |
| `glow` | `glow` | `--parlance-mic-glow` | number 0..1 | 0.5 | Glow strength. 0 is none. Radial glow, or an outer ring when flat. |
| `borderWidth` | `border-width` | `--parlance-mic-border-width` | number 0..4 | 1 | Border width in px. 0 is none. |
| `radius` | `radius` | `--parlance-mic-radius` | number 0..1 | 1 | Corner radius. 0 is square, 1 is a full pill. |

### Geometry

| JS option | Attribute | CSS custom property | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `size` | `size` | `--parlance-mic-size` | integer 16..256 | 40 | Button height in px. |
| `stretch` | `stretch` | `--parlance-mic-stretch` | number 1..6 | 3.1 | Open width as a multiple of size. |
| `openWidth` | `open-width` | `--parlance-mic-open-width` | integer 0..1024 | 0 | Explicit open width in px. 0 uses stretch. |
| `expand` | `expand` | `--parlance-mic-expand` | `start` \| `end` \| `center` | `start` | Which way the pill grows: start (inline start), end, or center (both ways). |
| `iconSide` | `icon-side` | `--parlance-mic-icon-side` | `auto` \| `start` \| `end` | `auto` | Side of the mic icon. auto puts it opposite the growth direction. |
| `icon` | `icon` | `--parlance-mic-icon` | `mic` \| `none` | `mic` | Mic glyph, or none. |
| `open` | `open` | `--parlance-mic-open` | `active` \| `always` | `active` | active: pill only while recording. always: stays a pill when idle. |

### Visual

| JS option | Attribute | CSS custom property | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `visual` | `visual` | `--parlance-mic-visual` | `strands` \| `bars` \| `line` \| `dots` \| `history` \| `meter` | `strands` | Visualisation inside the pill. |
| `barCount` | `bar-count` | `--parlance-mic-bar-count` | integer 2..48 | 12 | Bars, dots or meter segments. |
| `barWidth` | `bar-width` | `--parlance-mic-bar-width` | number 1..16 | 3 | Bar, column or dot size in px. |
| `barGap` | `bar-gap` | `--parlance-mic-bar-gap` | number 0..12 | 2 | Gap between bars, columns or segments in px. |
| `barRadius` | `bar-radius` | `--parlance-mic-bar-radius` | number 0..1 | 1 | Rounding of bars, columns and segments. |
| `lineWidth` | `line-width` | `--parlance-mic-line-width` | number 0.5..6 | 1.5 | Line thickness in px (line visual). |
| `gain` | `gain` | `--parlance-mic-gain` | number 0..4 | 1 | Amplitude multiplier. |
| `smoothing` | `smoothing` | `--parlance-mic-smoothing` | number 0..1 | 0.5 | Smoothing: temporal for bars and meter, plus curve smoothing for line. |
| `speed` | `speed` | `--parlance-mic-speed` | number 0.1..4 | 1 | Animation speed multiplier. |
| `mirror` | `mirror` | `--parlance-mic-mirror` | boolean | `true` | true: symmetric around the midline. false: grow from the bottom. |

### Motion

| JS option | Attribute | CSS custom property | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `motion` | `motion` | `--parlance-mic-motion` | `auto` \| `reduce` \| `full` | `auto` | auto follows prefers-reduced-motion. reduce or full forces it. |
| `fps` | `fps` | `--parlance-mic-fps` | integer 10..120 | 60 | Frame-rate cap. |
| `theme` | `theme` | `--parlance-mic-theme` | `light` \| `dark` \| `auto` | `auto` | Palette: light, dark, or auto (follows the system scheme). |

Notes:

- **Growth and icon side.** `expand: 'start'` grows toward the inline start (left in LTR), `end` toward the inline end, `center` both ways. `icon-side: 'auto'` (default) puts the icon opposite the growth direction; an explicit value sets the icon side and flips the growth to match. `expand` and `icon-side` are ignored for the icon when `center` is used.
- **Open.** `open: 'active'` (default) is a pill only while recording. `open: 'always'` stays a pill when idle.
- **Open width.** `open-width` in px wins over `stretch` when it is above zero.
- **Flat.** `fill: 'flat'` removes every gradient: the surface, the disc, the visuals and the spinner. The glow becomes a solid outer ring.
- **Glow and shadow.** Both scale from 0 (none). `glow` adds a radial halo behind the pill (gradient) or the outer ring (flat) and warms the disc.
- **Icon.** `icon: 'none'` hides the mic glyph. A custom icon slot was not built: the glyph is drawn on a canvas, so a slot would need a separate design. Use `icon: 'none'` and your own element beside it.
- **Motion.** `motion: 'auto'` follows `prefers-reduced-motion`; `reduce` or `full` forces it. `fps` caps the frame rate (default 60).

## React

```tsx
import { useEffect, useRef } from 'react';
import { defineParlanceMic, MIC_PRESETS, type ParlanceMicElement, type MicState, type MicLevel } from '@parlance/mic-button';
defineParlanceMic();

export function Mic({ state, onToggle, subscribeLevel }: {
  state: MicState; onToggle: () => void; subscribeLevel: (cb: (l: MicLevel) => void) => () => void;
}) {
  const ref = useRef<ParlanceMicElement>(null);
  useEffect(() => {
    const el = ref.current!;
    el.addEventListener('toggle', onToggle);
    return () => el.removeEventListener('toggle', onToggle);
  }, [onToggle]);
  // Options are a JS property: set them in an effect (or pass them as attributes).
  useEffect(() => {
    ref.current!.options = { ...MIC_PRESETS.glass, visual: 'bars' };
  }, []);
  // Levels bypass React state: push straight into the element every frame.
  useEffect(() => subscribeLevel((l) => ref.current?.setLevel(l)), [subscribeLevel]);
  return <parlance-mic ref={ref} preset="glass" visual="bars" size={40} state={state} />;
}
```

With React 18, declare `parlance-mic` in `JSX.IntrinsicElements`; React 19 passes attributes through natively.

## Without the custom element

```ts
import { RibbonRenderer, MIC_PRESETS } from '@parlance/mic-button';
const r = new RibbonRenderer().mount(containerDiv, {
  preset: 'glass',
  js: { visual: 'bars', barCount: 8 },   // JS layer (highest precedence)
  onExtent: (width, anchor) => { /* hit area: 'left' | 'right' | 'center' */ },
});
r.update(level, 'speech');   // or r.setLevel(level) / r.setState(state)
r.setStyle({ preset: 'neon', js: { visual: 'bars', barCount: 8 } });  // replaces all three layers: pass again what should stay
r.refresh();                     // re-read --parlance-mic-* custom properties
r.destroy();
```

`mount()` accepts a container (a canvas is created and positioned over it) or your own `<canvas>` (then position it with `r.box`). Each renderer runs one `requestAnimationFrame` loop that stops once idle, error or disabled has settled, when the tab is hidden, and when the canvas is off-screen (IntersectionObserver). Levels are interpolated internally, so a host feeding 20-30 Hz still renders fluidly at display rate.

## Events and properties

Events: `toggle` (bubbles, composed; `detail.state` is the state at click time) on click, Space or Enter.

Properties: `state`, `label` (aria-label, default "Dictate"), `disabled`, `level` (same as `setLevel()`), `options` (JS layer), `preset`, `size` and `theme` (the resolved values), `resolvedStyle` (the full resolved style), `variant` (always `'ribbon'`). Methods: `setLevel()`, `setOptions()`, `refreshTheme()`.

The inner button carries `aria-pressed` (listening/speech), `aria-busy` (finalizing) and a described-by status text ("Listening", "Transcribing", "Microphone error", ...).

## Feeding from the native engine

`parlance_level` maps 1:1:

| native (`parlance_level`) | `MicLevel`    |
| ------------------------- | ------------- |
| `rms`                     | `rms`         |
| `peak`                    | `peak`        |
| `speech_prob`             | `speechProb`  |
| `bands[8]`                | `bands`       |

```ts
const level = { rms: 0, peak: 0, speechProb: 0, bands: [0, 0, 0, 0, 0, 0, 0, 0] }; // reuse one object
function onNativeFrame(n /* parlance_level */) {
  level.rms = n.rms; level.peak = n.peak; level.speechProb = n.speech_prob;
  for (let i = 0; i < 8; i++) level.bands[i] = n.bands[i];
  mic.setLevel(level);
}
const STATE = { IDLE: 'idle', LISTENING: 'listening', SPEECH: 'speech', FINALIZING: 'finalizing', ERROR: 'error' };
mic.state = STATE[nativeStateName];
```

## Theming

All colours come from CSS custom properties (or the matching option). They are read from the element, so they inherit from any ancestor. Unset colours come from the palette for `theme`.

| property                     | light default | dark default |
| ---------------------------- | ------------- | ------------ |
| `--parlance-mic-accent`      | `#4b55f2`     | `#6f7bff`    |
| `--parlance-mic-accent-2`    | `#16b4d2`     | `#3fd8e6`    |
| `--parlance-mic-bg`          | `#eef0f5`     | `#2a2e38`    |
| `--parlance-mic-fg`          | `#353b4a`     | `#d9dce4`    |
| `--parlance-mic-on-accent`   | `#ffffff`     | `#ffffff`    |
| `--parlance-mic-error`       | `#d93d42`     | `#f0555a`    |
| `--parlance-mic-focus`       | accent        | accent       |

`theme="light" | "dark" | "auto"` (default `auto`, which follows `prefers-color-scheme`). The dark flag is also decided from the surface's luminance, so a dark `bg` (as in `neon`) gets dark-surface blending even under `theme="light"`.

## Accessibility

- The control is a native `<button>` with an `aria-label`, `aria-pressed` (recording), `aria-busy` (transcribing) and status text. It is keyboard operable with Space and Enter, has a visible focus ring (`--parlance-mic-focus`), and honours Windows forced colours.
- Under `prefers-reduced-motion` (or `motion="reduce"`) nothing moves continuously. The level is a ring that fills with loudness, finalizing is a static dashed ring with three dots, and error is a slashed mic. States still cross-fade. `open: 'always'` keeps a static pill.
- Colour is never the only signal: states differ in shape and motion (a pill, a spinner, a slash), not only in hue.

## Performance

Canvas 2D, zero runtime dependencies. One animation loop per button; it sleeps when idle, hidden or off-screen, and `fps` caps the frame rate. Data buffers (bars, line samples, history columns, dots, meter hold) are typed arrays allocated once and reused. Colour strings are formatted per frame where the canvas API needs them.

Library bundle: 14,673 bytes minified and gzipped (`src/index.ts`, esbuild). It was 11,130 bytes before the visuals and options were added.

## Migrating from 0.1

- `variant="aura"` and `variant="halo"` are retired. They fall back to the ribbon with one warning. The aura and halo sources are kept, unbuilt, in `attic/`.
- `variant="ribbon"` still works and is the only value.
- `expand` gained `center`. `motion` and `theme` are unchanged.
- The `palette` option is replaced by the colour options (`accent`, `accent2`, `bg`, `fg`, `onAccent`, `error`) and their CSS properties.
- `reducedMotion` on the renderer is replaced by `style.motion` (`'auto' | 'reduce' | 'full'`).
- Renderer options: `preset`, `js`, `attrs` (style layers) replace `palette`, `reducedMotion`, `theme` and `expand`.
