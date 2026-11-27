import { useEffect, useRef, type ButtonHTMLAttributes, type CSSProperties } from 'react';
import type { DictationApi } from './useDictation';

export interface MicButtonProps extends Omit<ButtonHTMLAttributes<HTMLButtonElement>, 'onClick'> {
  dictation: DictationApi;
  /** Drop the default look and style it yourself (data-state is set for CSS hooks). */
  unstyled?: boolean;
  size?: number;
}

/**
 * Accessible toggle. Keeps focus in the composer (mousedown is prevented) so
 * dictated text lands at the caret. Exposes `data-state` =
 * idle | loading | listening | speaking | processing | error.
 */
export function MicButton({ dictation, unstyled, size = 32, style, children, ...rest }: MicButtonProps) {
  const ring = useRef<HTMLSpanElement>(null);
  const d = dictation.controller;
  useEffect(() => {
    if (!d) return;
    return d.subscribeLevel((l) => {
      if (ring.current) ring.current.style.transform = `scale(${1 + l * 0.6})`;
    });
  }, [d]);

  const { status, speaking } = dictation;
  const on = dictation.listening;
  const state = status === 'error' ? 'error' : status === 'loading' ? 'loading' : on ? (speaking ? 'speaking' : 'listening') : status === 'processing' ? 'processing' : 'idle';
  const label = on ? 'Stop dictation' : status === 'loading' ? 'Loading speech model' : 'Start dictation';

  const base: CSSProperties = unstyled
    ? {}
    : {
        position: 'relative',
        width: size,
        height: size,
        borderRadius: size / 2,
        border: 0,
        display: 'inline-grid',
        placeItems: 'center',
        cursor: d ? 'pointer' : 'default',
        color: on ? '#fff' : 'var(--parlance-mic-fg, currentColor)',
        background: on ? 'var(--parlance-mic-active, #e5484d)' : 'var(--parlance-mic-bg, transparent)',
        transition: 'background 120ms, color 120ms',
      };

  return (
    <button
      type="button"
      aria-label={label}
      aria-pressed={on}
      title={label}
      data-state={state}
      disabled={!d}
      onMouseDown={(e) => e.preventDefault()}
      onClick={() => dictation.toggle()}
      style={{ ...base, ...style }}
      {...rest}
    >
      {!unstyled && (
        <span
          ref={ring}
          aria-hidden
          style={{
            position: 'absolute',
            inset: 0,
            borderRadius: '50%',
            background: 'var(--parlance-mic-active, #e5484d)',
            opacity: on ? 0.25 : 0,
            transition: 'transform 80ms linear, opacity 150ms',
          }}
        />
      )}
      {children ?? <MicIcon size={Math.round(size * 0.55)} busy={status === 'processing' || status === 'loading'} />}
    </button>
  );
}

export function MicIcon({ size = 18, busy = false }: { size?: number; busy?: boolean }) {
  return (
    <svg width={size} height={size} viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" style={{ position: 'relative', opacity: busy ? 0.6 : 1 }} aria-hidden>
      <rect x="9" y="3" width="6" height="11" rx="3" />
      <path d="M5 11a7 7 0 0 0 14 0" />
      <path d="M12 18v3" />
    </svg>
  );
}
