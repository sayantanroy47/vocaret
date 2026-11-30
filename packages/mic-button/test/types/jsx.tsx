// Type test (checked by `npm run typecheck`, never run) against the real @types/react.
// The same file is checked twice: test/types/tsconfig.json (automatic runtime,
// "jsx": "react-jsx") and test/types/tsconfig.classic.json ("jsx": "react").
// Only `@vocaret/mic-button/react` is imported for the JSX typings, no
// hand-written IntrinsicElements.
import type {} from '../../src/react';
import * as React from 'react';
import type { MicToggleEvent, VocaretMicElement } from '../../src/index';

export function Ok() {
  const ref = React.useRef<VocaretMicElement>(null);
  React.useEffect(() => {
    ref.current?.addEventListener('toggle', (e: MicToggleEvent) => e.detail.on);
  }, []);
  return (
    <div>
      <vocaret-mic ref={ref} preset="glass" visual="bars" bar-count={8} accent="var(--brand)" size={40} state="speech" label="Dictate" />
      {/* The engine's closing states are taken too (shown as idle). */}
      <vocaret-mic state="finished" />
      <vocaret-mic
        key="second"
        className="mic"
        style={{ marginTop: 4 }}
        accent-2="#0af"
        listening-accent="red"
        mirror={false}
        bar-count="12"
        expand="center"
        disabled
        options={{ visual: 'line' }}
        labels={{ label: 'Diktieren' }}
        level={null}
      >
        <span>Diktieren</span>
      </vocaret-mic>
    </div>
  );
}

export function Bad() {
  const divRef = React.useRef<HTMLDivElement>(null);
  return (
    <div>
      {/* @ts-expect-error unknown state */}
      <vocaret-mic state="recording" />
      {/* @ts-expect-error unknown preset */}
      <vocaret-mic preset="loud" />
      {/* @ts-expect-error unknown visual (a literal union, not a string) */}
      <vocaret-mic visual="loud" />
      {/* @ts-expect-error wrong value type */}
      <vocaret-mic bar-count={{ n: 3 }} />
      {/* @ts-expect-error non-numeric text for a number option */}
      <vocaret-mic bar-count="many" />
      {/* @ts-expect-error unknown attribute */}
      <vocaret-mic colour="red" />
      {/* @ts-expect-error ref is typed as the element class */}
      <vocaret-mic ref={divRef} />
      {/* @ts-expect-error toggle is not a JSX prop: listen with addEventListener through a ref */}
      <vocaret-mic onToggle={(e: MicToggleEvent) => e.detail.on} />
    </div>
  );
}
