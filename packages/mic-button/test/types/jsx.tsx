// Type test (checked by `npm run typecheck`, never run): <parlance-mic> in TSX
// with only `@parlance/mic-button/react` imported, no hand-written IntrinsicElements.
import type {} from '../../src/react';
import { useRef } from 'react';
import type { MicToggleEvent, ParlanceMicElement } from '../../src/index';

export function Ok() {
  const ref = useRef<ParlanceMicElement>(null);
  ref.current?.addEventListener('toggle', (e: MicToggleEvent) => e.detail.on);
  return (
    <div>
      <parlance-mic ref={ref} preset="glass" visual="bars" bar-count={8} accent="var(--brand)" size={40} state="speech" label="Dictate" />
      <parlance-mic accent-2="#0af" listening-accent="red" mirror={false} expand="center" options={{ visual: 'line' }} labels={{ label: 'Diktieren' }} />
    </div>
  );
}

export function Bad() {
  return (
    <div>
      {/* @ts-expect-error unknown state */}
      <parlance-mic state="recording" />
      {/* @ts-expect-error unknown preset */}
      <parlance-mic preset="loud" />
      {/* @ts-expect-error wrong value type */}
      <parlance-mic bar-count={{ n: 3 }} />
    </div>
  );
}
