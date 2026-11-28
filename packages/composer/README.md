# @parlance/composer

Binds a `<textarea>` to the Parlance engine. Zero runtime dependencies, ESM.

- **Live dictation at the caret.** Each take's running transcript is rendered
  where the caret was when the mic turned on, including a correction that
  replaced an earlier utterance (`join` "replace").
- **Voice commands.** The engine reports a command spoken as a sentence of its
  own (`parlance_event.command`); the composer applies it to the draft:
  "Replace X with Y." (finds `useState` for "use state" and keeps the
  identifier style), "Delete X.", "Delete the last word / sentence.", "New
  line.", "New paragraph.", "Make that a (numbered) list.", "Scratch that."
  (undo), "Clear everything.", "Send it." (calls `onSend`). When a replace or
  delete target is not in the draft, the sentence is dictated instead.
- **Suggestions.** Words the engine was unsure of get a dotted underline;
  words a stage rewrote (vocabulary, spoken symbols, self-correction) a solid
  one. Hovering shows a popover: what was heard, sound-alike vocabulary terms,
  or keep. Typing into a word drops its underline.

```ts
import { Composer } from '@parlance/composer';

const composer = new Composer(textarea, {
  vocabulary: () => harnessTerms,      // sound-alike suggestions for unsure words
  onSend: () => submit(),              // "Send it."
  onEffect: (fx) => fx.command && showStatus(fx.command.label),
});

// Call startTake() once per take, when the mic turns ON (not on every click):
// it anchors the take at the caret and replaces a selection.
mic.addEventListener('toggle', (e) => {
  if ((e as CustomEvent).detail.state === 'idle') {
    composer.startTake();
    engine.start();
  } else {
    engine.stop();
  }
});
engine.onEvent = (e) => composer.handle(e);                   // partial / final / finished / cancelled
```

Events are the engine's events with the C API's field names (as
`parlance-cli stream` prints them): `kind`, `text`, `transcript`, `join`,
`command`, `command_target`, `command_replacement`, `command_said`, and
`words` (`text`, `confidence`, `flags`, `original`). Turn on
`word_details` in the session config for underlines.

## Suggestions: use, restyle, replace, or turn off

| you want | do |
|---|---|
| the built-in underlines and popover | nothing (the default) |
| different colours | set `--parlance-uncertain`, `--parlance-corrected`, `--parlance-pop-bg`, `--parlance-pop-ink`, `--parlance-pop-line`, `--parlance-pop-chip` |
| your own CSS from scratch | `injectStyles: false`, then style `.parlance-ul.uncertain`, `.parlance-ul.corrected` (2 px underline boxes) and `.parlance-pop` |
| your own popover (with the built-in underlines and positioning) | `renderSuggestions` (below) |
| no suggestions at all | `suggestions: false`: dictation and commands still work |
| your own underline UI in another editor | use `Draft`: `liveSpans()`, `choose(id, text)`, `dismiss(id)` |

```ts
new Composer(textarea, {
  renderSuggestions: ({ span, choose, dismiss }) => {
    const menu = document.createElement('div');
    menu.className = 'my-menu';
    for (const alt of span.alternatives) {
      const b = document.createElement('button');
      b.textContent = alt;
      b.onmousedown = (e) => e.preventDefault(); // keep the caret in the textarea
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

`span.kind` is `'uncertain'` (the engine was unsure) or `'corrected'` (a
stage rewrote it; `alternatives[0]` is what was heard). The composer adds
the returned element to the page, places it under the word
(`position: fixed`; it flips above near the bottom edge) and removes it when
the pointer leaves both the word and the element. The element can be
anything, including one rendered by a framework into a container you return.

`Draft` is the same logic without a DOM (text, caret, take, commands, undo,
spans), for other editors or tests.

`apps/demo` uses it end to end: `npm run demo`.
