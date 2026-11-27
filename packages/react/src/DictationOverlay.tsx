import { useCallback, useEffect, useLayoutEffect, useRef, useState, type CSSProperties } from 'react';
import { createPortal } from 'react-dom';
import type { LiveSpan } from '@parlance/core';
import type { DictationApi } from './useDictation';

export interface DictationOverlayProps {
  dictation: DictationApi;
  /** Show the floating status pill (listening / transcribing / toasts). Default true. */
  status?: boolean;
  /** Where the pill sits relative to the composer. Default 'top-end'. */
  placement?: 'top-end' | 'top-start' | 'bottom-end' | 'bottom-start';
  /** Portal container. Default document.body. */
  container?: HTMLElement;
  zIndex?: number;
}

const V = {
  uncertain: 'var(--parlance-uncertain, #e5484d)',
  vocab: 'var(--parlance-vocab, #3e8bff)',
  repair: 'var(--parlance-repair, #a970ff)',
  bg: 'var(--parlance-surface, rgba(22, 24, 29, 0.96))',
  fg: 'var(--parlance-on-surface, #f4f5f7)',
  muted: 'var(--parlance-muted, #a4a9b4)',
  accent: 'var(--parlance-accent, #3ecf8e)',
  radius: 'var(--parlance-radius, 10px)',
  font: 'var(--parlance-font, ui-sans-serif, system-ui, -apple-system, "Segoe UI", sans-serif)',
};

type Rect = { left: number; top: number; width: number; height: number };
type Placed = { span: LiveSpan; rects: Rect[] };

/**
 * Underlines, alternative picker and status pill, positioned over the
 * composer without touching its DOM. Everything uses inline styles and the
 * Web Animations API, so it works under strict CSP (no <style>, no data: URIs).
 */
export function DictationOverlay({ dictation, status = true, placement = 'top-end', container, zIndex = 2147483000 }: DictationOverlayProps) {
  const d = dictation.controller;
  const adapter = d?.adapter;
  const [, force] = useState(0);
  const rerender = useCallback(() => force((n) => n + 1), []);
  const [placed, setPlaced] = useState<Placed[]>([]);
  const [box, setBox] = useState<Rect | null>(null);
  const [hover, setHover] = useState<number | null>(null);
  const [dismissedFor, setDismissedFor] = useState<number | null>(null);

  // re-measure on scroll/resize/edits
  useEffect(() => {
    if (!adapter) return;
    const el = adapter.element;
    let raf = 0;
    const kick = () => {
      cancelAnimationFrame(raf);
      raf = requestAnimationFrame(rerender);
    };
    window.addEventListener('scroll', kick, true);
    window.addEventListener('resize', kick);
    const ro = el && typeof ResizeObserver !== 'undefined' ? new ResizeObserver(kick) : null;
    if (el) ro?.observe(el);
    const un = adapter.subscribe(kick);
    return () => {
      cancelAnimationFrame(raf);
      window.removeEventListener('scroll', kick, true);
      window.removeEventListener('resize', kick);
      ro?.disconnect();
      un();
    };
  }, [adapter, rerender]);

  const geomKey = useRef('');
  useLayoutEffect(() => {
    if (!adapter) return;
    const r = adapter.getClientRect?.();
    const clip = r ? { left: r.left, top: r.top, width: r.width, height: r.height } : null;
    const out: Placed[] = [];
    const commit = () => {
      // only update when geometry actually changed, or we'd re-render forever
      const key = JSON.stringify([clip, out.map((p) => [p.span.id, p.span.alternatives, p.rects])]);
      if (key === geomKey.current) return;
      geomKey.current = key;
      setBox(clip);
      setPlaced(out);
    };
    if (!adapter.getRangeRects) return commit();
    for (const span of dictation.spans) {
      const rects = adapter
        .getRangeRects(span.start, span.end)
        .filter((x) => x.width > 0)
        .filter((x) => !clip || (x.bottom > clip.top + 1 && x.top < clip.top + clip.height - 1))
        .map((x) => ({ left: x.left, top: x.top, width: x.width, height: x.height }));
      if (rects.length) out.push({ span, rects });
    }
    commit();
  });

  // hover hit-testing (the composer keeps pointer events; we only listen)
  useEffect(() => {
    const el = adapter?.element;
    if (!el) return;
    const move = (e: MouseEvent) => {
      const hit = placed.find((p) => p.rects.some((r) => e.clientX >= r.left - 2 && e.clientX <= r.left + r.width + 2 && e.clientY >= r.top && e.clientY <= r.top + r.height + 4));
      if (hit) {
        clearTimeout(leaveTimer.current);
        setHover(hit.span.id);
      } else scheduleLeave();
    };
    el.addEventListener('mousemove', move);
    el.addEventListener('mouseleave', scheduleLeave);
    return () => {
      el.removeEventListener('mousemove', move);
      el.removeEventListener('mouseleave', scheduleLeave);
    };
  }, [adapter, placed]);

  // Grace period so the pointer can travel from the word to the picker.
  const leaveTimer = useRef<ReturnType<typeof setTimeout>>(undefined);
  const overPicker = useRef(false);
  function scheduleLeave() {
    clearTimeout(leaveTimer.current);
    leaveTimer.current = setTimeout(() => !overPicker.current && setHover(null), 350);
  }
  useEffect(() => () => clearTimeout(leaveTimer.current), []);

  // caret inside a span → that span is active
  const sel = adapter?.getSelection();
  const focused = !!adapter?.element && typeof document !== 'undefined' && document.activeElement === adapter.element;
  const caretSpan = focused && sel && sel.start === sel.end ? placed.find((p) => sel.start >= p.span.start && sel.start <= p.span.end) : undefined;
  const active = placed.find((p) => p.span.id === hover) ?? caretSpan;
  const showPicker = active && active.span.id !== dismissedFor && (active.span.alternatives.length > 0 || active.span.original);

  // Alt+1..9 picks an alternative of the active span; Alt+0 keeps it.
  useEffect(() => {
    if (!active || !d) return;
    const key = (e: KeyboardEvent) => {
      if (!e.altKey || e.ctrlKey || e.metaKey) return;
      const n = Number(e.key);
      if (!Number.isInteger(n)) return;
      e.preventDefault();
      if (n === 0) d.dismissSpan(active.span.id);
      else {
        const alt = active.span.alternatives[n - 1];
        if (alt) d.chooseAlternative(active.span.id, alt);
      }
    };
    window.addEventListener('keydown', key, true);
    return () => window.removeEventListener('keydown', key, true);
  }, [active, d]);

  useEffect(() => setDismissedFor(null), [active?.span.id]);

  if (!d || typeof document === 'undefined') return null;

  const layer: CSSProperties = { position: 'fixed', inset: 0, pointerEvents: 'none', zIndex, fontFamily: V.font };
  const clipStyle: CSSProperties | undefined = box
    ? { position: 'fixed', left: box.left, top: box.top, width: box.width, height: box.height, overflow: 'hidden', pointerEvents: 'none' }
    : undefined;

  return createPortal(
    <div data-parlance-overlay="" style={layer}>
      <div style={clipStyle}>
        {placed.flatMap(({ span, rects }) =>
          rects.map((r, i) => <Underline key={`${span.id}-${i}`} span={span} rect={r} box={box} emphasised={active?.span.id === span.id} />),
        )}
      </div>
      {showPicker && active && (
        <Picker
          placed={active}
          onPick={(alt) => d.chooseAlternative(active.span.id, alt)}
          onKeep={() => d.dismissSpan(active.span.id)}
          onClose={() => setDismissedFor(active.span.id)}
          onHover={(over) => {
            overPicker.current = over;
            if (over) clearTimeout(leaveTimer.current);
            else scheduleLeave();
          }}
        />
      )}
      {status && box && <StatusPill dictation={dictation} box={box} placement={placement} />}
      <div aria-live="polite" style={{ position: 'absolute', width: 1, height: 1, overflow: 'hidden', clipPath: 'inset(50%)' }}>
        {dictation.toast?.text ?? (dictation.status === 'listening' ? 'Listening' : '')}
      </div>
    </div>,
    container ?? document.body,
  );
}

function Underline({ span, rect, box, emphasised }: { span: LiveSpan; rect: Rect; box: Rect | null; emphasised: boolean }) {
  const ox = box?.left ?? 0;
  const oy = box?.top ?? 0;
  const color = V[span.kind];
  // Lower confidence → stronger underline.
  const strength = span.kind === 'uncertain' ? 0.55 + 0.45 * (1 - Math.min(1, span.confidence / 0.6)) : 0.85;
  const base: CSSProperties = {
    position: 'absolute',
    left: rect.left - ox,
    top: rect.top - oy + rect.height - 3,
    width: rect.width,
    height: 3,
    opacity: emphasised ? 1 : strength,
    transition: 'opacity 120ms',
  };
  if (span.kind === 'uncertain') {
    return (
      <div
        style={{
          ...base,
          backgroundImage: `linear-gradient(135deg, transparent 0 35%, ${color} 35% 65%, transparent 65%), linear-gradient(45deg, transparent 0 35%, ${color} 35% 65%, transparent 65%)`,
          backgroundSize: '6px 6px',
          backgroundPosition: '0 0, 3px 0',
          backgroundRepeat: 'repeat-x',
        }}
      />
    );
  }
  return <div style={{ ...base, height: 0, top: (base.top as number) + 1, borderBottom: `2px ${span.kind === 'vocab' ? 'dotted' : 'dashed'} ${color}` }} />;
}

const KIND_LABEL = { uncertain: 'Not sure I heard this', vocab: 'Matched your vocabulary', repair: 'Applied your correction' };

const ALT = typeof navigator !== 'undefined' && /Mac|iPhone|iPad/.test(navigator.platform || navigator.userAgent) ? '⌥' : 'Alt+';

function Picker({
  placed,
  onPick,
  onKeep,
  onClose,
  onHover,
}: {
  placed: Placed;
  onPick(a: string): void;
  onKeep(): void;
  onClose(): void;
  onHover(over: boolean): void;
}) {
  useEffect(() => () => onHover(false), []); // eslint-disable-line react-hooks/exhaustive-deps
  const { span } = placed;
  const r = placed.rects[0];
  const ref = useRef<HTMLDivElement>(null);
  const [pos, setPos] = useState({ left: r.left, top: r.top - 8 });
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const w = el.offsetWidth;
    const h = el.offsetHeight;
    const left = Math.max(8, Math.min(r.left, window.innerWidth - w - 8));
    const top = r.top - h - 6 < 8 ? r.top + r.height + 6 : r.top - h - 6;
    setPos({ left, top });
  }, [r.left, r.top, r.height, span.id]);

  const keep = (e: React.MouseEvent) => e.preventDefault(); // keep focus in the composer
  const chip: CSSProperties = {
    font: 'inherit',
    fontSize: 13,
    lineHeight: '18px',
    padding: '4px 9px',
    borderRadius: 7,
    border: '1px solid rgba(255,255,255,0.12)',
    background: 'rgba(255,255,255,0.06)',
    color: V.fg,
    cursor: 'pointer',
    display: 'inline-flex',
    alignItems: 'center',
    gap: 6,
  };
  const kbd: CSSProperties = { fontSize: 10, color: V.muted, fontVariantNumeric: 'tabular-nums' };
  const title =
    span.kind === 'uncertain' ? `${KIND_LABEL.uncertain} · ${Math.round(span.confidence * 100)}%` : KIND_LABEL[span.kind];

  return (
    <div
      ref={ref}
      role="listbox"
      aria-label={title}
      onMouseDown={keep}
      onMouseEnter={() => onHover(true)}
      onMouseLeave={() => onHover(false)}
      style={{
        position: 'fixed',
        left: pos.left,
        top: pos.top,
        pointerEvents: 'auto',
        background: V.bg,
        color: V.fg,
        borderRadius: V.radius,
        padding: 8,
        boxShadow: '0 8px 28px rgba(0,0,0,0.28), 0 0 0 1px rgba(255,255,255,0.06)',
        maxWidth: 420,
        fontSize: 13,
      }}
    >
      <div style={{ display: 'flex', alignItems: 'center', gap: 8, marginBottom: 6, color: V.muted, fontSize: 11, letterSpacing: 0.2 }}>
        <span style={{ width: 8, height: 8, borderRadius: 4, background: V[span.kind], flex: 'none' }} />
        <span style={{ flex: 1 }}>{title}</span>
        <button type="button" aria-label="Close" onClick={onClose} style={{ ...chip, padding: '0 6px', border: 0, background: 'transparent', color: V.muted }}>
          ×
        </button>
      </div>
      <div style={{ display: 'flex', flexWrap: 'wrap', gap: 6 }}>
        {span.alternatives.slice(0, 9).map((a, i) => (
          <button key={a} type="button" role="option" aria-selected={false} style={chip} onClick={() => onPick(a)}>
            {a}
            <span style={kbd}>{ALT}{i + 1}</span>
          </button>
        ))}
        <button type="button" style={{ ...chip, color: V.accent }} onClick={onKeep}>
          Keep “{span.expect}”<span style={kbd}>{ALT}0</span>
        </button>
      </div>
      {span.original && span.kind !== 'uncertain' && (
        <div style={{ marginTop: 6, color: V.muted, fontSize: 11 }}>Heard: “{span.original}”</div>
      )}
    </div>
  );
}

function StatusPill({ dictation, box, placement }: { dictation: DictationApi; box: Rect; placement: DictationOverlayProps['placement'] }) {
  const { status, partial, progress, toast, pendingSubmit, error, speaking, queued } = dictation;
  const d = dictation.controller!;
  const ref = useRef<HTMLDivElement>(null);
  const bars = useRef<HTMLSpanElement[]>([]);
  const [w, setW] = useState(0);

  useEffect(() => d.subscribeLevel((l) => bars.current.forEach((b, i) => b && (b.style.transform = `scaleY(${0.25 + Math.min(1, l * (1.6 - i * 0.25 + (i % 2) * 0.3))})`))), [d]);
  useLayoutEffect(() => setW(ref.current?.offsetWidth ?? 0));

  const listening = status === 'listening';
  let body: React.ReactNode = null;
  if (error && status === 'error') body = <span style={{ color: V.uncertain }}>{error}</span>;
  else if (pendingSubmit)
    body = (
      <>
        <Countdown />
        <span>Sending…</span>
        <PillButton onClick={() => dictation.cancelSubmit()}>Cancel · Esc</PillButton>
      </>
    );
  else if (toast)
    body = (
      <>
        <span>{toast.text}</span>
        {toast.undoable && <PillButton onClick={() => dictation.undo()}>Undo</PillButton>}
      </>
    );
  else if (status === 'loading') body = <span>Loading speech model{progress !== undefined ? ` · ${Math.round(progress * 100)}%` : '…'}</span>;
  else if (listening)
    body = (
      <>
        <span aria-hidden style={{ display: 'inline-flex', gap: 2, alignItems: 'center', height: 14 }}>
          {[0, 1, 2, 3].map((i) => (
            <span key={i} ref={(el) => void (el && (bars.current[i] = el))} style={{ width: 3, height: 14, borderRadius: 2, background: speaking ? V.accent : V.muted, transform: 'scaleY(0.25)', transition: 'transform 60ms linear' }} />
          ))}
        </span>
        <span style={{ color: partial ? V.fg : V.muted, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap', maxWidth: 340, direction: 'rtl', textAlign: 'left' }}>
          <bdi>{partial || (queued ? 'Transcribing…' : 'Listening')}</bdi>
        </span>
      </>
    );
  else if (status === 'processing') body = <span style={{ color: V.muted }}>Transcribing…</span>;
  if (!body) return null;

  const left = placement?.endsWith('end') ? box.left + box.width - w : box.left;
  const top = placement?.startsWith('top') ? box.top - 36 : box.top + box.height + 6;

  return (
    <div
      ref={ref}
      style={{
        position: 'fixed',
        left: Math.max(8, left),
        top: Math.max(8, top),
        display: 'flex',
        alignItems: 'center',
        gap: 8,
        height: 30,
        padding: '0 10px',
        borderRadius: 15,
        background: V.bg,
        color: V.fg,
        fontSize: 12.5,
        boxShadow: '0 6px 20px rgba(0,0,0,0.22), 0 0 0 1px rgba(255,255,255,0.06)',
        pointerEvents: 'auto',
        whiteSpace: 'nowrap',
      }}
      onMouseDown={(e) => e.preventDefault()}
    >
      {body}
    </div>
  );
}

function PillButton({ children, onClick }: { children: React.ReactNode; onClick(): void }) {
  return (
    <button
      type="button"
      onClick={onClick}
      style={{ font: 'inherit', fontSize: 12, color: V.accent, background: 'transparent', border: 0, padding: '2px 4px', cursor: 'pointer', fontWeight: 600 }}
    >
      {children}
    </button>
  );
}

function Countdown() {
  const ref = useRef<HTMLSpanElement>(null);
  useEffect(() => {
    const a = ref.current?.animate([{ transform: 'scaleX(1)' }, { transform: 'scaleX(0)' }], { duration: 1500, easing: 'linear', fill: 'forwards' });
    return () => a?.cancel();
  }, []);
  return (
    <span style={{ width: 28, height: 4, borderRadius: 2, background: 'rgba(255,255,255,0.15)', overflow: 'hidden', display: 'inline-block' }}>
      <span ref={ref} style={{ display: 'block', height: '100%', background: V.accent, transformOrigin: 'left' }} />
    </span>
  );
}
