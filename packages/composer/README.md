# @vocaret/composer

Binds a `<textarea>` to the Vocaret engine. Zero runtime dependencies, ESM.

- **Live dictation at the caret.** Each take's running transcript is rendered
  where the caret was when the mic turned on, including a correction that
  replaced an earlier utterance (the engine's transcript already carries it).
  The tail the engine may still change gets a faint wash until it settles.
- **The caret stays yours.** It follows the dictated text while it sits at
  the end of it. Click or type somewhere else during a take and it stays
  there; the dictation goes on where it was.
- **Voice commands.** The engine reports a command spoken as a sentence of its
  own (`vocaret_event.command`); the composer applies it to the draft:
  "Replace X with Y." (finds `useState` for "use state" and keeps the
  identifier style), "Delete X.", "Delete the last word / sentence.", "New
  line.", "New paragraph.", "Make that a (numbered) list.", "Scratch that."
  (undo), "Clear everything.", "Send it." (calls `onSend`), and the other
  phrasings and German forms listed in
  [INTEGRATION.md](../../INTEGRATION.md#voice-commands). When a replace or
  delete target is not in the draft, or the command is turned off, the
  sentence is dictated instead.
- **Suggestions.** Words the engine was unsure of get a dotted underline;
  words a stage rewrote (vocabulary, spoken symbols, self-correction) a thin
  solid one. Hovering one, or pressing <kbd>Ctrl</kbd>+<kbd>.</kbd>
  (<kbd>⌘</kbd><kbd>.</kbd> on macOS), offers what was heard, sound-alike
  vocabulary terms, or keep. Typing into a word drops its underline.

```ts
import { Composer } from '@vocaret/composer';

const composer = new Composer(textarea, {
  vocabulary: () => harnessTerms,      // sound-alike suggestions for unsure words
  onSend: () => submit(),              // "Send it."
  onEffect: (fx) => fx.command && showStatus(fx.command.label),
});

// Call startTake() once per take, when the mic turns ON (not on every click):
// it anchors the take at the caret and replaces a selection.
// `dictation` is your link to the engine: IPC to @vocaret/node, a Tauri command, a WebSocket.
mic.addEventListener('toggle', (e) => {
  if (e.detail.on) {                     // true when the click asks to start
    composer.startTake();
    dictation.start();
  } else {
    dictation.stop();
  }
});
dictation.onEvent = (e) => composer.handle(e);                // partial / final / finished / cancelled
```

Events are the engine's events with the C API's field names, which is how
`@vocaret/node` delivers them: `kind`, `text`, `transcript`,
`transcript_stable_bytes`, `join`, `command`, `command_target`,
`command_replacement`, `command_said`, and `words` (`text`, `confidence`,
`flags`, `original`). From Rust, serialise the fields under these names.
Underlines need per-word details: on by default in `@vocaret/node`
(`wordDetails`), `word_details` in a Rust or C session config.

## Options

`new Composer(textarea, options)`; every option is optional.

| option | default | |
|---|---|---|
| `vocabulary` | none | `() => string[]`: terms offered as sound-alikes for unsure words |
| `commands` | `true` | which voice commands to apply: `true`, `false`, or a list of `Command` values (below) |
| `onSend` | none | "Send it." was said |
| `onEffect` | none | `(effect: Effect) => void` after a command (applied or dictated) or a send |
| `suggestions` | `true` | underlines, the popover and the shortcut; `false` keeps dictation and commands only |
| `liveTail` | `true` | mark the live take's unsettled tail (`.vocaret-live`) |
| `injectStyles` | `true` | add the built-in stylesheet; `false`: style the classes below yourself |
| `shortcut` | `'Mod+.'` | key that opens the suggestion for the underlined word at or before the caret: a string such as `'Ctrl+Shift+K'` (`Mod` is Cmd on macOS, Ctrl elsewhere; also `Alt`/`Option`, `Shift`, `Meta`/`Cmd`), a `(e: KeyboardEvent) => boolean`, or `false` |
| `labels` | English | `Partial<SuggestionLabels>`: `menu(span)` (the menu's accessible name), `reason(span)` (the line saying why the word is marked), `keep(span)` |
| `renderSuggestions` | built-in | `(ctx: SuggestionContext) => HTMLElement \| null`: your own popover (below) |

## Methods

| | |
|---|---|
| `startTake()` | the mic turned on: dictation goes at the caret, replacing a selection. Called while the previous take is still finishing (the mic was turned off and on again before `finished`), the new take begins when that one ends, after its text |
| `handle(event): Effect` | one engine event (`partial`, `final`, `finished`, `cancelled`; others are ignored). `finished` ends the take and keeps its text; `cancelled` removes what the take dictated (since `startTake()`, or since its last voice command) |
| `openSuggestions(): boolean` | what the shortcut does; false when no underlined word is at or before the caret |
| `closeSuggestions()` | close the popover if one is open |
| `refresh()` | measure again: after a style change that neither resizes the textarea nor changes its attributes (a font swapped through an ancestor's class). Resizes, attribute changes and web-font loads are picked up on their own |
| `destroy()` | remove every listener, observer and timer the composer added, and its nodes (the one shared `<style>` element stays, for other composers on the page); idempotent |
| `draft` | the `Draft` behind it (below) |

`Effect` is `{ send?: boolean, command?: { kind, applied, label, dictated?, disabled? } }`:
`applied` when the command edited the draft (or asked to send), `dictated`
when its sentence went in as text instead, `disabled` when that was because
of the `commands` option.

## Voice commands: engine switch and host filter

There are two switches. The engine-side one is the session's cleanup mask:
with the `COMMANDS` bit (`VOCARET_CLEANUP_COMMANDS`, on in the default
cleanup) the engine reports a command sentence in `command` instead of
dictating it; with the bit off it never reports commands and every sentence is
plain text. The `commands` option is the per-command filter on top, for a host
that wants, say, "new line" but not "send it":

```ts
import { Command, Composer } from '@vocaret/composer';

new Composer(textarea, { commands: [Command.NewLine, Command.NewParagraph, Command.Undo] });
composer.draft.commands = false; // can change at any time
```

A command that is not enabled is dictated: its sentence (`command_said`, e.g.
"Send it.") is inserted at the caret with the usual spacing, and `Effect`
reports `{ applied: false, dictated: true, disabled: true }`. `Command` has
`NewLine`, `NewParagraph`, `Undo`, `Replace`, `Delete`, `DeleteLastWord`,
`DeleteLastSentence`, `BulletList`, `NumberedList`, `Send`, `Clear`.

"Scratch that" restores the draft as it was before the last dictation or
command. An edit made in between (typing, the host) is carried into the
restored text when it lies outside what that step changed; when it overlaps,
the step is dropped. Emptying the draft (a message was sent) drops every step,
so nothing from before it can come back.

## Suggestions

| | |
|---|---|
| pointer | rest on an underlined word: the popover opens under it (above when there is no room) and closes 250 ms after the pointer leaves both |
| <kbd>Ctrl</kbd>+<kbd>.</kbd> / <kbd>⌘</kbd><kbd>.</kbd> | opens it for the word at or nearest before the caret (scrolling the textarea to it if needed), focus on the first item |
| arrows, <kbd>Home</kbd>, <kbd>End</kbd> | move between items (left and right follow the text direction) |
| <kbd>Enter</kbd>, <kbd>Space</kbd> | choose |
| <kbd>Esc</kbd>, <kbd>Tab</kbd> | close; focus returns to the textarea with the caret and selection where they were |
| click outside | close |

The built-in popover is a `role="menu"` of `menuitem` buttons with a roving
tab stop, named "Suggestions for “word”" and described by the reason line.
Choosing replaces the word (the old text becomes its alternative, so the
choice can be reversed the same way) and keeps the caret where it was. The
popover stays attached to its word while the page or the textarea scrolls or
resizes, closes when the word scrolls out of view, and uses the browser's top
layer where available, so no stacking context can hide it. Escape in the
textarea is consumed (`preventDefault`, `stopPropagation`) only while a
popover is open.

| you want | do |
|---|---|
| the built-in underlines and popover | nothing (the default) |
| different colours, fonts, radius | set the custom properties below |
| your own CSS from scratch | `injectStyles: false`, then style the classes below; placement and layout stay |
| your own popover (with the built-in underlines, placement and dismissal) | `renderSuggestions` (below) |
| no suggestions at all | `suggestions: false`: dictation and commands still work |
| your own underline UI in another editor | use `Draft`: `liveSpans()`, `choose(id, text)`, `dismiss(id)`, `liveRange()` |

```ts
new Composer(textarea, {
  renderSuggestions: ({ span, choose, dismiss, via }) => {
    const menu = document.createElement('div');
    menu.className = 'my-menu';
    for (const alt of span.alternatives) {
      const b = document.createElement('button');
      b.textContent = alt;                         // never innerHTML: the text is untrusted
      b.onmousedown = (e) => e.preventDefault();   // keep the caret in the textarea
      b.onclick = () => choose(alt);
      menu.append(b);
    }
    const keep = document.createElement('button');
    keep.textContent = 'Keep';
    keep.onclick = dismiss;
    menu.append(keep);
    return menu; // or null: no popover for this word
  },
});
```

`SuggestionContext` has `span` (`kind` is `'uncertain'`, the engine was
unsure, or `'corrected'`, a stage rewrote it and `alternatives[0]` is what was
heard), `rect` (the word on screen), `via` (`'pointer'` or `'keyboard'`),
`choose(text)`, `dismiss()` and `close()`. The composer wraps the element in a
`.vocaret-pop-host`, places it, and gives it the same dismissal as the
built-in one: Escape, Tab, an outside click, the word scrolling out of view.
Opened from the keyboard, focus goes to its first `[role="menuitem"]`,
`[role="option"]` or button, and the arrow keys move between those.

## Styling

The stylesheet goes in a cascade layer, `@layer vocaret`, inserted first, so
any rule of yours wins without `!important`. Set the custom properties on
`:root` (or on the shadow host when the textarea is in a shadow root): the
layer and the popover live in `<body>` (or in the shadow root), not inside
your composer's markup.

| custom property | default | |
|---|---|---|
| `--vocaret-uncertain` | amber (lighter in a dark theme) | dotted underline of unsure words |
| `--vocaret-corrected` | the textarea's text colour at 36% | underline of rewritten words |
| `--vocaret-live` | the textarea's text colour at 9% | wash behind the unsettled tail |
| `--vocaret-underline-offset` | `0px` | raise the underlines (positive) from the bottom of the glyph box |
| `--vocaret-layer-z` | `2147483000` | z-index of the underline layer. It sits above the page so that no stacking context of yours can hide it; where something else is on top of the textarea (a dialog, a menu) the marks under it are left out, checked a few times a second |
| `--vocaret-pop-z` | `2147483001` | z-index of the popover where the top layer is not available |
| `--vocaret-pop-bg`, `--vocaret-pop-ink` | near-white / near-black (dark: the reverse) | popover background and text; the rest derive from these two |
| `--vocaret-pop-muted` | ink at 64% | reason line, "keep", shortcut hint |
| `--vocaret-pop-line` | ink at 14% | popover border |
| `--vocaret-pop-chip`, `--vocaret-pop-chip-hover` | ink at 6% / 11% | alternative buttons |
| `--vocaret-focus` | ink at 72% | focus ring |
| `--vocaret-pop-shadow` | two soft layers | popover shadow |
| `--vocaret-pop-radius` | `8px` | popover corner radius |
| `--vocaret-font` | `system-ui` | popover text |
| `--vocaret-word-font` | the textarea's font | alternatives, so `useState` looks as it will in the draft |

Light or dark follows the textarea itself: the composer reads its text colour
and sets `data-scheme="light"` or `"dark"` on the layer and the popover host,
so a dark composer on a light OS (or the reverse) is right; when the colour
cannot be read, `prefers-color-scheme` decides. Under
`prefers-reduced-motion: reduce` nothing animates; under `forced-colors:
active` the marks use system colours (dotted `CanvasText`, solid `GrayText`,
dashed for the tail, a `Highlight` outline on the open word).

| class / attribute | what |
|---|---|
| `.vocaret-layer` | fixed layer over the textarea, clipped to its text area; `[data-scheme]` |
| `.vocaret-ul.uncertain`, `.vocaret-ul.corrected` | one box per line of a marked word, covering the glyphs; the underline is drawn at its bottom |
| `.vocaret-ul.active` | the word whose popover is open |
| `.vocaret-live` | one box per line of the unsettled tail |
| `.vocaret-pop-host` | positioned wrapper (layout only, inline); `[data-placement="below"\|"above"]`, `[data-scheme]`, `[data-state="closing"]` during the exit animation, `dir` from the textarea |
| `.vocaret-pop` | the built-in popover; `[data-kind]`, `[data-placement]` |
| `.vocaret-pop .why`, `.hint` | reason line; the shortcut hint (shown when opened by hovering) |
| `.vocaret-pop .alts` | the `role="menu"` row; `button.alt`, `button.keep` |

With `injectStyles: false` the boxes, the layer and the popover host keep
their inline layout (positions, sizes, clipping, z-index) and nothing else:
no colours, borders, shadows or animation.

## Hosts

- **Shadow DOM.** A textarea inside a shadow root works: the layer, the
  popover and the stylesheet go into that shadow root, and focus is read from
  it.
- **IME.** While the user composes (Chinese, Japanese, Korean input methods),
  the composer does not write to the textarea, which would cancel the
  composition; dictation keeps going in the draft. When the composition ends,
  both are merged: nothing typed or dictated is lost or doubled, and where
  they meet the composed text follows the dictated text.
- **Several composers** on a page are independent and share one stylesheet.
- **SSR.** Importing the package touches no DOM; only `new Composer()` does.
- **Untrusted text.** Engine and suggestion text is only ever set with
  `textContent`.

## Draft

`Draft` is the same logic without a DOM, for other editors or tests:
`value`, `caret`, `spans`, `takeActive`, `commands`, `canUndo`,
`setText(value, caret)`, `replace(start, end, text)`, `startTake(selectionEnd)`,
`handle(event): Effect`, `takeText()`, `liveSpans()`, `choose(id, text)`,
`dismiss(id)`, `commandEnabled(kind)`, and `liveRange()`:

```ts
const r = draft.liveRange(); // { start, settled, end } | null
// [start, settled) is settled, [settled, end) can still change.
```

`liveRange()` is null when no take is running or nothing of it is live (after
a command, or after the user edited the live text). The settled part comes from
`transcript_stable_bytes`, which counts UTF-8 bytes; `utf16Offset(text,
bytes)` converts such a count to a string index. Without it a partial is all
unsettled and a final all settled.

Text helpers are exported too: `findSpoken`, `splitIdentifier`, `applyStyle`,
`detectStyle`, `listify`, `suggestTerms`, `phoneticKey`, `utf16Offset`.
Sentence commands and lists know `。！？` as well as `.!?`, and spoken targets
are found in scripts without letter case (Chinese, Japanese, Korean, Arabic,
Hebrew, Thai, Devanagari).

`apps/playground` uses it end to end: `npm run playground` in this repository.
