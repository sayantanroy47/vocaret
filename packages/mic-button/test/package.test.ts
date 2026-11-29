import { existsSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { describe, expect, it } from 'vitest';
import { buildManifest } from '../scripts/manifest.mjs';
import * as api from '../src/index';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const pkg = JSON.parse(readFileSync(join(root, 'package.json'), 'utf8'));

describe('custom-elements.json', () => {
  it('is up to date with the option table (npm run build regenerates it)', () => {
    const committed = JSON.parse(readFileSync(join(root, 'custom-elements.json'), 'utf8'));
    expect(committed).toEqual(buildManifest(api as unknown as Record<string, unknown>));
  });

  it('is declared and shipped', () => {
    expect(pkg.customElements).toBe('custom-elements.json');
    expect(pkg.files).toContain('custom-elements.json');
  });

  it('lists every attribute, custom property and the toggle event', () => {
    const decl = (buildManifest(api as unknown as Record<string, unknown>) as any).modules[0].declarations[0];
    const attrs = decl.attributes.map((a: { name: string }) => a.name);
    for (const k of api.OPTION_KEYS) {
      expect(attrs).toContain(api.attributeName(k));
      expect(decl.cssProperties.map((p: { name: string }) => p.name)).toContain(api.cssPropertyName(k));
    }
    expect(attrs).toEqual(expect.arrayContaining(['state', 'disabled', 'label', 'preset']));
    expect(decl.events[0].name).toBe('toggle');
  });
});

describe('package exports', () => {
  // Targets the build produces: tsup entries (tsup.config.ts) plus scripts/postbuild.mjs.
  const built = new Set(['./dist/index.js', './dist/index.d.ts', './dist/define.js', './dist/define.d.ts', './dist/react.js', './dist/react.d.ts']);

  it('puts types first and has a default condition for every entry', () => {
    for (const [entry, target] of Object.entries<Record<string, string> | string>(pkg.exports)) {
      if (typeof target === 'string') {
        expect(existsSync(join(root, target)), entry).toBe(true);
        continue;
      }
      const keys = Object.keys(target).filter((k) => k !== 'source');
      expect(keys[0], entry).toBe('types');
      expect(keys.at(-1), entry).toBe('default');
      for (const k of keys) expect(built.has(target[k]), `${entry} ${k} -> ${target[k]}`).toBe(true);
      // `source` (in-repo TypeScript) is only on runtime entries; the React entry is types-only.
      if (target.source) expect(existsSync(join(root, target.source)), `${entry} source`).toBe(true);
    }
  });

  it('exports the React typings entry', () => {
    expect(pkg.exports['./react'].types).toBe('./dist/react.d.ts');
  });

  it('every built target exists when dist has been built', () => {
    if (!existsSync(join(root, 'dist/index.js'))) return;
    for (const f of built) expect(existsSync(join(root, f)), f).toBe(true);
  });
});
