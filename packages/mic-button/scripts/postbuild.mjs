// Runs after tsup: ships the React JSX typings (types-only entry) and writes
// custom-elements.json from the built package, so both follow the source.
import { copyFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { buildManifest } from './manifest.mjs';

const pkg = join(dirname(fileURLToPath(import.meta.url)), '..');

// `@parlance/mic-button/react`: src/react.d.ts imports './index', which is dist/index.d.ts here.
copyFileSync(join(pkg, 'src/react.d.ts'), join(pkg, 'dist/react.d.ts'));
writeFileSync(join(pkg, 'dist/react.js'), '// Types only: see react.d.ts.\nexport {};\n');

const api = await import(pathToFileURL(join(pkg, 'dist/index.js')).href);
writeFileSync(join(pkg, 'custom-elements.json'), `${JSON.stringify(buildManifest(api), null, 2)}\n`);
