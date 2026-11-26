import { useEffect, useLayoutEffect, useMemo, useRef, useState, useSyncExternalStore, type RefObject } from 'react';
import { Dictation, type DictationOptions, type DictationState } from '../session';
import type { ComposerAdapter } from '../types';
import { textareaAdapter } from '../adapters/textarea';
import { contentEditableAdapter } from '../adapters/contenteditable';

type Target = RefObject<HTMLElement | null> | ComposerAdapter | null | undefined;

export interface UseDictationOptions extends Omit<DictationOptions, 'adapter'> {
  /** A ref to your <textarea>/<input>/contenteditable, or your own ComposerAdapter. */
  target: Target;
  hotkeys?: {
    /** Toggle listening, e.g. "Mod+Shift+Space" (Mod = ⌘ on macOS, Ctrl elsewhere). */
    toggle?: string;
    /** Hold to talk, e.g. "Alt+Space" or "F9". */
    hold?: string;
  };
}

export interface DictationApi extends DictationState {
  controller: Dictation | null;
  listening: boolean;
  start(): void;
  stop(): void;
  toggle(): void;
  cancel(): void;
  cancelSubmit(): void;
  undo(): void;
}

const IDLE: DictationState = { status: 'idle', speaking: false, partial: '', pendingSubmit: false, spans: [], queued: 0 };
const noop = () => () => {};

function isAdapter(t: Target | HTMLElement): t is ComposerAdapter {
  return !!t && typeof (t as ComposerAdapter).getText === 'function';
}

export function adapterFor(el: HTMLElement): ComposerAdapter {
  if (el instanceof HTMLTextAreaElement || el instanceof HTMLInputElement) return textareaAdapter(el);
  if (el.isContentEditable) return contentEditableAdapter(el);
  throw new Error('useDictation: target must be a textarea, input, contenteditable element, or a ComposerAdapter');
}

/**
 * React binding. The controller is created once per (composer, engine) and
 * all other options are read live, so passing inline callbacks/arrays is fine.
 */
export function useDictation(options: UseDictationOptions): DictationApi {
  const { target, engine, hotkeys, ...rest } = options;
  const [controller, setController] = useState<Dictation | null>(null);
  const latest = useRef(rest);
  latest.current = rest;

  // Resolve the element after mount; refs are null during the first render.
  const [el, setEl] = useState<HTMLElement | ComposerAdapter | null>(null);
  useLayoutEffect(() => {
    const next = isAdapter(target) ? target : (target?.current ?? null);
    if (next !== el) setEl(next);
  });

  useEffect(() => {
    if (!el) return;
    const adapter = isAdapter(el) ? el : adapterFor(el);
    const d = new Dictation({ ...latest.current, engine, adapter });
    setController(d);
    return () => {
      d.dispose();
      setController(null);
    };
  }, [el, engine]);

  useEffect(() => {
    controller?.setOptions(latest.current);
  });

  const state = useSyncExternalStore(controller?.subscribe ?? noop, controller?.getState ?? (() => IDLE), () => IDLE);

  // hotkeys + Esc to cancel a pending send
  useEffect(() => {
    if (!controller) return;
    const toggle = hotkeys?.toggle ? parseCombo(hotkeys.toggle) : null;
    const hold = hotkeys?.hold ? parseCombo(hotkeys.hold) : null;
    let holding = false;
    const down = (e: KeyboardEvent) => {
      if (e.key === 'Escape' && controller.getState().pendingSubmit) {
        e.preventDefault();
        e.stopPropagation();
        controller.cancelSubmit();
        return;
      }
      if (toggle && matches(e, toggle)) {
        e.preventDefault();
        void controller.toggle();
      } else if (hold && matches(e, hold) && !e.repeat && !holding) {
        e.preventDefault();
        holding = true;
        void controller.start();
      }
    };
    const up = (e: KeyboardEvent) => {
      if (holding && hold && (e.key.toLowerCase() === hold.key || e.code.toLowerCase() === hold.key)) {
        holding = false;
        void controller.stop();
      }
    };
    window.addEventListener('keydown', down, true);
    window.addEventListener('keyup', up, true);
    return () => {
      window.removeEventListener('keydown', down, true);
      window.removeEventListener('keyup', up, true);
    };
  }, [controller, hotkeys?.toggle, hotkeys?.hold]);

  return useMemo(
    () => ({
      ...state,
      controller,
      listening: state.status === 'listening' || (state.status === 'loading' && !!controller?.listening),
      start: () => void controller?.start(),
      stop: () => void controller?.stop(),
      toggle: () => void controller?.toggle(),
      cancel: () => controller?.cancel(),
      cancelSubmit: () => controller?.cancelSubmit(),
      undo: () => controller?.undoLast(),
    }),
    [state, controller],
  );
}

interface Combo {
  key: string;
  ctrl: boolean;
  meta: boolean;
  alt: boolean;
  shift: boolean;
}

const isMac = () => typeof navigator !== 'undefined' && /Mac|iPhone|iPad/.test(navigator.platform || navigator.userAgent);

export function parseCombo(s: string): Combo {
  const parts = s.split('+').map((p) => p.trim().toLowerCase());
  const c: Combo = { key: '', ctrl: false, meta: false, alt: false, shift: false };
  for (const p of parts) {
    if (p === 'mod') isMac() ? (c.meta = true) : (c.ctrl = true);
    else if (p === 'ctrl' || p === 'control') c.ctrl = true;
    else if (p === 'cmd' || p === 'meta') c.meta = true;
    else if (p === 'alt' || p === 'option') c.alt = true;
    else if (p === 'shift') c.shift = true;
    else c.key = p === 'space' ? ' ' : p;
  }
  return c;
}

function matches(e: KeyboardEvent, c: Combo) {
  const key = e.key.toLowerCase();
  const code = e.code.toLowerCase();
  const keyOk = key === c.key || code === c.key || code === `key${c.key}` || (c.key === ' ' && code === 'space');
  return keyOk && e.ctrlKey === c.ctrl && e.metaKey === c.meta && e.altKey === c.alt && e.shiftKey === c.shift;
}
