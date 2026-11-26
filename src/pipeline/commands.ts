import type { Action } from '../types';
import { endsSentence, norm, surface, type Tok } from '../text/tokens';

export interface CommandOptions {
  /** Master switch. Default true. */
  enabled?: boolean;
  /** "send it" / "submit". Default true (with a cancellable delay in the session). */
  submit?: boolean;
  /** "replace X with Y", "delete X", "clear everything". Default true. */
  edit?: boolean;
  /** "new line", "make that a list". Default true. */
  format?: boolean;
  /**
   * Optional wake word. When set, only sentences that start with it are
   * commands ("Parlance, send it"). Useful for prose-heavy users.
   */
  prefix?: string;
}

export type Segment = { kind: 'dictation'; toks: Tok[] } | { kind: 'command'; action: Action; said: string };

const UNDO = /^(?:(?:scratch|strike|undo|erase|delete|remove) (?:that|this|the last (?:bit|part|sentence|line|thing))|never ?mind|undo)$/;
const NEWLINE = /^(?:new|next) line$/;
const PARAGRAPH = /^new paragraph$/;
const LIST = /^(?:(?:make|turn) (?:that|this|it) (?:into )?(?:a |an )?(bulleted |bullet |numbered |ordered )?list|(bullet|number) (?:that|this|it))$/;
const SUBMIT = /^(?:send|submit)(?: (?:it|that|this|it now|the message))?$/;
const CANCEL = /^(?:cancel|wait|hold on|dont send(?: it)?|do not send(?: it)?|stop sending)$/;
const STOP = /^(?:stop (?:listening|dictation|dictating)|end dictation|mic off)$/;
const CLEAR = /^(?:clear|delete|erase) (?:everything|all|it all|the (?:draft|message|whole thing))$/;
const DEL_LAST = /^(?:delete|remove) (?:the )?last (word|sentence)$/;

/** Split tokens into sentences (each keeps its trailing punctuation). */
export function sentences(toks: Tok[]): Tok[][] {
  const out: Tok[][] = [];
  let cur: Tok[] = [];
  for (const t of toks) {
    cur.push(t);
    if (endsSentence(t)) {
      out.push(cur);
      cur = [];
    }
  }
  if (cur.length) out.push(cur);
  return out;
}

/**
 * A sentence is a command only if the *whole sentence* is one. "We should
 * send it after review." stays prose; "…after review. Send it." submits.
 */
export function parseCommands(toks: Tok[], opts: CommandOptions = {}): Segment[] {
  if (opts.enabled === false) return toks.length ? [{ kind: 'dictation', toks }] : [];
  const sents = sentences(toks);
  const segs: Segment[] = [];
  const prefix = opts.prefix ? norm(opts.prefix) : '';

  const pushDictation = (s: Tok[]) => {
    const last = segs[segs.length - 1];
    if (last && last.kind === 'dictation') last.toks.push(...s);
    else segs.push({ kind: 'dictation', toks: [...s] });
  };

  sents.forEach((sent, idx) => {
    const content = sent.filter((t) => norm(t.core));
    let words = content.map((t) => norm(t.core));
    let body = content;
    const isLast = idx === sents.length - 1;

    if (prefix) {
      if (words[0] !== prefix) return pushDictation(sent);
      words = words.slice(1);
      body = body.slice(1);
    }
    const phrase = words.join(' ');
    const said = sent.map(surface).join(' ');

    // "literally scratch that" → dictate the words themselves
    if (words[0] === 'literally' && words.length > 1) {
      const rest = sent.slice(sent.indexOf(body[0]) + 1);
      if (rest.length) rest[0] = { ...rest[0], lead: body[0].lead + rest[0].lead };
      return pushDictation(rest);
    }

    const cmd = (action: Action) => segs.push({ kind: 'command', action, said });

    if (UNDO.test(phrase)) {
      // Inside one utterance, "scratch that" drops the sentence just said.
      const last = segs[segs.length - 1];
      if (last && last.kind === 'dictation') {
        const inner = sentences(last.toks);
        inner.pop();
        if (inner.length) last.toks = inner.flat();
        else segs.pop();
        return;
      }
      return cmd({ type: 'undo-last' });
    }
    if (opts.format !== false && NEWLINE.test(phrase)) return cmd({ type: 'newline', text: '\n' });
    if (opts.format !== false && PARAGRAPH.test(phrase)) return cmd({ type: 'newline', text: '\n\n' });
    const list = opts.format !== false ? phrase.match(LIST) : null;
    if (list) {
      const kind = (list[1] ?? list[2] ?? '').trim();
      return cmd({ type: 'listify', ordered: kind === 'numbered' || kind === 'ordered' || kind === 'number' });
    }
    if (STOP.test(phrase)) return cmd({ type: 'stop' });
    if (CANCEL.test(phrase) && segs.length === 0 && sents.length === 1) return cmd({ type: 'cancel-submit' });
    if (opts.submit !== false && isLast && SUBMIT.test(phrase)) return cmd({ type: 'submit' });

    if (opts.edit !== false) {
      if (CLEAR.test(phrase)) return cmd({ type: 'clear' });
      const dl = phrase.match(DEL_LAST);
      if (dl) return cmd({ type: 'delete', target: dl[1] === 'word' ? 'last-word' : 'last-sentence', fallback: said });

      const verb = words[0];
      if ((verb === 'replace' || verb === 'change' || verb === 'swap') && words.length >= 4) {
        const sepWords = verb === 'replace' || verb === 'swap' ? ['with', 'by'] : ['to', 'into'];
        const sep = words.findIndex((w, i) => i > 1 && i < words.length - 1 && sepWords.includes(w));
        if (sep > 1) {
          const target = body.slice(1, sep).map((t) => t.core);
          const replacement = body.slice(sep + 1).map((t) => t.core);
          return cmd({ type: 'replace', target, replacement, fallback: said });
        }
      }
      if ((verb === 'delete' || verb === 'remove') && words.length >= 2 && words.length <= 6) {
        let from = 1;
        if (words[1] === 'the' && words[2] === 'word') from = 3;
        else if (words[1] === 'word') from = 2;
        const target = body.slice(from).map((t) => t.core);
        if (target.length) return cmd({ type: 'delete', target, fallback: said });
      }
    }
    pushDictation(sent);
  });
  return segs;
}
