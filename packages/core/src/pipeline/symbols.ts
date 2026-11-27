import { COMMON_WORDS, FUNCTION_WORDS, norm, type Tok } from '../text/tokens';

/**
 * Spoken symbols → characters, for the paths, flags and commands people
 * dictate to coding agents:
 *
 *   "source slash components slash app dot tsx" → "source/components/app.tsx"
 *   "run npm test dash dash watch"              → "run npm test --watch"
 *   "git commit dash m"                         → "git commit -m"
 *   "ls minus la"                               → "ls -la"
 *   "type slash compact"                        → "type /compact"
 *   "the dot env file"                          → "the .env file"
 *   "payments dash service"                     → "payments-service"
 *
 * A symbol word is only converted when it has a real word to attach to on
 * its right, so "a slash" or "replace dash with slash" stay prose. Vocabulary
 * runs first, so known terms ("composer dot tsx") keep their exact spelling.
 * Say "literally slash" at the start of a sentence to keep the word.
 */

type Mode = 'infix' | 'flag' | 'dash';

const SYMBOLS: Record<string, { ch: string; mode: Mode }> = {
  slash: { ch: '/', mode: 'infix' },
  backslash: { ch: '\\', mode: 'infix' },
  dot: { ch: '.', mode: 'infix' },
  underscore: { ch: '_', mode: 'infix' },
  hyphen: { ch: '-', mode: 'infix' },
  tilde: { ch: '~', mode: 'infix' },
  dash: { ch: '-', mode: 'dash' },
  minus: { ch: '-', mode: 'flag' },
};

/** Words a path/identifier never glues onto: "run /compact", not "run/compact". */
const NO_GLUE_LEFT = new Set([
  ...COMMON_WORDS,
  ...'open type call invoke edit create rename import export install uninstall say hit enter press cd ls cat npm npx pnpm yarn git cargo pip node python run in into'.split(' '),
]);

const isWord = (t: Tok | undefined): t is Tok => !!t && !!t.core && !t.lead && !(norm(t.core) in SYMBOLS);
const NUMBER_WORDS = new Set('zero one two three four five six seven eight nine ten eleven twelve twenty thirty forty fifty hundred thousand x y n i'.split(' '));
const numeric = (t: Tok | undefined) => !!t && (/^\d+(?:\.\d+)?$/.test(t.core) || NUMBER_WORDS.has(norm(t.core)));

export function applySymbols(input: Tok[]): Tok[] {
  const toks = input.map((t) => ({ ...t }));
  const out: Tok[] = [];
  for (let i = 0; i < toks.length; i++) {
    const t = toks[i];
    const sym = !t.tag && !t.lead ? SYMBOLS[norm(t.core)] : undefined;
    if (!sym) {
      out.push(t);
      continue;
    }

    // A run of symbol words: "dash dash", "dot dot slash". Commas the engine
    // put between them are pauses, not punctuation.
    let j = i;
    let chars = '';
    let mode: Mode = sym.mode;
    let broken = false;
    while (j < toks.length && !toks[j].tag && !toks[j].lead && SYMBOLS[norm(toks[j].core)]) {
      chars += SYMBOLS[norm(toks[j].core)].ch;
      if (j > i) mode = SYMBOLS[norm(toks[j].core)].mode === 'infix' ? 'infix' : mode;
      if (/[^,]/.test(toks[j].trail)) {
        broken = true; // "…dot." ends the sentence: nothing to attach to
        break;
      }
      j++;
    }
    const right = toks[j];
    const left = out[out.length - 1];
    // The engine wrote the symbol as well as the word ("slash /review"): keep the written one.
    if (!broken && right?.core.startsWith(chars)) {
      out.push(right);
      i = j;
      continue;
    }
    const leftOk = isWord(left) && !left.trail && !NO_GLUE_LEFT.has(norm(left.core)) && !(norm(left.core) in SYMBOLS);
    if (broken || !isWord(right) || FUNCTION_WORDS.has(norm(right.core)) || (numeric(left) && numeric(right))) {
      // leave as words (also "five minus two")
      for (let k = i; k < Math.min(j + 1, toks.length); k++) out.push(toks[k]);
      i = Math.min(j, toks.length - 1);
      continue;
    }

    // dash: "dash dash watch" / "dash m" are flags; "payments dash service" is a hyphen.
    let glueLeft: boolean;
    if (mode === 'flag') glueLeft = false;
    else if (mode === 'dash') glueLeft = leftOk && chars.length === 1 && right.core.length > 1;
    else glueLeft = leftOk;

    const merged: Tok = {
      lead: glueLeft ? left!.lead : '',
      core: (glueLeft ? left!.core : '') + chars + right.core,
      trail: right.trail,
      confidence: Math.min(right.confidence, ...toks.slice(i, j).map((x) => x.confidence), glueLeft ? left!.confidence : 1),
      alternatives: [],
      start: glueLeft ? left!.start : t.start,
      end: right.end,
    };
    if (glueLeft) out[out.length - 1] = merged;
    else out.push(merged);
    i = j; // right was consumed
  }
  return out;
}
