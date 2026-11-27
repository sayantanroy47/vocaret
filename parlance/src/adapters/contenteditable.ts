import type { ComposerAdapter } from '../types';

const BLOCK = new Set(['DIV', 'P', 'LI', 'UL', 'OL', 'PRE', 'BLOCKQUOTE', 'H1', 'H2', 'H3', 'H4', 'H5', 'H6']);

type Seg = { node: Node; start: number; len: number; kind: 'text' | 'break' };

/**
 * Plain-text model over a contenteditable element: text nodes, <br> and
 * block boundaries become "\n". Rich editors (Lexical, ProseMirror, TipTap,
 * Slate) should implement ComposerAdapter over their own document model and
 * transactions instead; this is the reference for simple composers.
 */
export function contentEditableAdapter(el: HTMLElement): ComposerAdapter {
  let last = { start: 0, end: 0 };

  const model = (root: Node = el): { text: string; segs: Seg[] } => {
    const segs: Seg[] = [];
    let text = '';
    const walk = (n: Node, first: boolean) => {
      if (n.nodeType === Node.TEXT_NODE) {
        const d = (n as Text).data;
        segs.push({ node: n, start: text.length, len: d.length, kind: 'text' });
        text += d;
        return;
      }
      if (n.nodeName === 'BR') {
        segs.push({ node: n, start: text.length, len: 1, kind: 'break' });
        text += '\n';
        return;
      }
      const block = n !== root && BLOCK.has(n.nodeName);
      if (block && !first && text && !text.endsWith('\n')) text += '\n';
      let i = 0;
      n.childNodes.forEach((c) => walk(c, i++ === 0 && first));
    };
    walk(root, true);
    return { text, segs };
  };

  const toPoint = (offset: number): { node: Node; offset: number } => {
    const { segs } = model();
    for (const s of segs) {
      if (s.kind === 'text' && offset <= s.start + s.len && offset >= s.start) return { node: s.node, offset: offset - s.start };
      if (s.kind === 'break' && offset === s.start) {
        const p = s.node.parentNode!;
        return { node: p, offset: Array.prototype.indexOf.call(p.childNodes, s.node) };
      }
    }
    return { node: el, offset: el.childNodes.length };
  };

  const fromPoint = (node: Node, offset: number): number => {
    const r = document.createRange();
    r.setStart(el, 0);
    r.setEnd(node, offset);
    const frag = document.createElement('div');
    frag.appendChild(r.cloneContents());
    return model(frag).text.length;
  };

  const readSel = () => {
    const s = window.getSelection();
    if (!s || !s.rangeCount) return;
    const r = s.getRangeAt(0);
    if (!el.contains(r.startContainer)) return;
    last = { start: fromPoint(r.startContainer, r.startOffset), end: fromPoint(r.endContainer, r.endOffset) };
  };

  const select = (start: number, end: number) => {
    const a = toPoint(start);
    const b = toPoint(end);
    const r = document.createRange();
    r.setStart(a.node, a.offset);
    r.setEnd(b.node, b.offset);
    const s = window.getSelection()!;
    s.removeAllRanges();
    s.addRange(r);
    return r;
  };

  return {
    element: el,
    getText: () => model().text,
    getSelection() {
      readSel();
      return last;
    },
    setSelection(start, end) {
      el.focus({ preventScroll: true });
      select(start, end);
      last = { start, end };
    },
    replace(start, end, text) {
      el.focus({ preventScroll: true });
      const r = select(start, end);
      let ok = false;
      try {
        ok = text ? document.execCommand('insertText', false, text) : start === end || document.execCommand('delete');
      } catch {}
      if (!ok) {
        r.deleteContents();
        if (text) r.insertNode(document.createTextNode(text));
        el.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: text }));
      }
      const caret = start + text.length;
      try {
        select(caret, caret);
      } catch {}
      last = { start: caret, end: caret };
    },
    subscribe(cb) {
      const on = () => {
        readSel();
        cb();
      };
      const onSel = () => {
        const s = window.getSelection();
        if (s?.rangeCount && el.contains(s.getRangeAt(0).startContainer)) on();
      };
      el.addEventListener('input', on);
      document.addEventListener('selectionchange', onSel);
      const mo = new MutationObserver(() => cb());
      mo.observe(el, { childList: true, subtree: true, characterData: true });
      return () => {
        el.removeEventListener('input', on);
        document.removeEventListener('selectionchange', onSel);
        mo.disconnect();
      };
    },
    getClientRect: () => el.getBoundingClientRect(),
    focus: () => el.focus(),
    getRangeRects(start, end) {
      try {
        const a = toPoint(start);
        const b = toPoint(end);
        const r = document.createRange();
        r.setStart(a.node, a.offset);
        r.setEnd(b.node, b.offset);
        return Array.from(r.getClientRects());
      } catch {
        return [];
      }
    },
  };
}
