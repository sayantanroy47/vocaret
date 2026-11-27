import type { ComposerAdapter } from '../types';

type Field = HTMLTextAreaElement | HTMLInputElement;

const MIRROR_PROPS = [
  'direction', 'boxSizing', 'width', 'overflowX', 'overflowY',
  'borderTopWidth', 'borderRightWidth', 'borderBottomWidth', 'borderLeftWidth', 'borderStyle',
  'paddingTop', 'paddingRight', 'paddingBottom', 'paddingLeft',
  'fontStyle', 'fontVariant', 'fontWeight', 'fontStretch', 'fontSize', 'fontSizeAdjust', 'lineHeight', 'fontFamily',
  'fontFeatureSettings', 'fontKerning', 'textAlign', 'textTransform', 'textIndent', 'letterSpacing', 'wordSpacing', 'tabSize',
  'whiteSpace', 'wordBreak', 'overflowWrap',
] as const;

/**
 * Adapter for <textarea> (and single-line <input>). Edits go through
 * `execCommand('insertText')` so the browser's own undo stack keeps working
 * and React-controlled fields receive a normal input event; falls back to
 * the native value setter + synthetic input event.
 */
export function textareaAdapter(el: Field): ComposerAdapter {
  let last = { start: el.selectionStart ?? el.value.length, end: el.selectionEnd ?? el.value.length };
  const remember = () => {
    if (document.activeElement === el) last = { start: el.selectionStart ?? 0, end: el.selectionEnd ?? 0 };
  };

  let mirror: HTMLDivElement | null = null;

  return {
    element: el,
    getText: () => el.value,
    getSelection() {
      remember();
      const n = el.value.length;
      return { start: Math.min(last.start, n), end: Math.min(last.end, n) };
    },
    setSelection(start, end) {
      el.focus({ preventScroll: true });
      el.setSelectionRange(start, end);
      last = { start, end };
    },
    replace(start, end, text) {
      const expected = el.value.slice(0, start) + text + el.value.slice(end);
      el.focus({ preventScroll: true });
      el.setSelectionRange(start, end);
      let ok = false;
      try {
        ok = text ? document.execCommand('insertText', false, text) : start === end || document.execCommand('delete');
      } catch {
        ok = false;
      }
      if (!ok || el.value !== expected) {
        const proto = el instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
        Object.getOwnPropertyDescriptor(proto, 'value')!.set!.call(el, expected);
        el.dispatchEvent(new InputEvent('input', { bubbles: true, inputType: 'insertText', data: text }));
      }
      const caret = start + text.length;
      el.setSelectionRange(caret, caret);
      last = { start: caret, end: caret };
    },
    subscribe(cb) {
      const on = () => {
        remember();
        cb();
      };
      const onSel = () => document.activeElement === el && on();
      const evs = ['input', 'select', 'keyup', 'mouseup', 'focus'] as const;
      evs.forEach((e) => el.addEventListener(e, on));
      document.addEventListener('selectionchange', onSel);
      // Hosts sometimes set .value programmatically (e.g. clearing after send) without events.
      let seen = el.value;
      const poll = setInterval(() => {
        if (el.value !== seen) {
          seen = el.value;
          cb();
        }
      }, 300);
      const unsubInput = () => (seen = el.value);
      el.addEventListener('input', unsubInput);
      return () => {
        evs.forEach((e) => el.removeEventListener(e, on));
        el.removeEventListener('input', unsubInput);
        document.removeEventListener('selectionchange', onSel);
        clearInterval(poll);
        mirror?.remove();
        mirror = null;
      };
    },
    getClientRect: () => el.getBoundingClientRect(),
    focus: () => el.focus(),
    getRangeRects(start, end) {
      if (!el.isConnected || start >= end) return [];
      const r = el.getBoundingClientRect();
      if (!mirror) {
        mirror = document.createElement('div');
        mirror.setAttribute('aria-hidden', 'true');
        mirror.dataset.parlanceMirror = '';
        document.body.appendChild(mirror);
      }
      const cs = getComputedStyle(el);
      const st = mirror.style;
      for (const p of MIRROR_PROPS) (st as any)[p] = (cs as any)[p];
      st.position = 'fixed';
      st.visibility = 'hidden';
      st.pointerEvents = 'none';
      st.left = `${r.left}px`;
      st.top = `${r.top}px`;
      st.height = 'auto';
      st.margin = '0';
      st.overflow = 'hidden';
      if (el instanceof HTMLTextAreaElement) {
        st.whiteSpace = 'pre-wrap';
        st.overflowWrap = cs.overflowWrap || 'break-word';
        // account for a vertical scrollbar narrowing the text box
        const sb = el.offsetWidth - el.clientWidth - parseFloat(cs.borderLeftWidth) - parseFloat(cs.borderRightWidth);
        if (sb > 0) st.paddingRight = `${parseFloat(cs.paddingRight) + sb}px`;
      } else st.whiteSpace = 'pre';

      const v = el.value;
      mirror.textContent = '';
      mirror.append(document.createTextNode(v.slice(0, start)));
      const span = document.createElement('span');
      span.textContent = v.slice(start, end);
      mirror.append(span, document.createTextNode(v.slice(end) || '​'));

      const out: DOMRect[] = [];
      for (const rect of Array.from(span.getClientRects())) {
        out.push(new DOMRect(rect.left - el.scrollLeft, rect.top - el.scrollTop, rect.width, rect.height));
      }
      return out;
    },
  };
}
