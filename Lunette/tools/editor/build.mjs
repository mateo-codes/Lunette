// Bundle src/main.js into dist/editor.js. Run by tools/build_editor.sh, which
// then hands the result to tools/generate_editor.py to become EditorBundle.h.
//
// LICENCES. CodeMirror's sources carry no per-file notice, so esbuild's
// --legal-comments has nothing to keep. MIT asks that the notice travel with
// every copy, and this bundle is copied onto every watch. So the LICENSE file of
// every package that ends up in the bundle is read from node_modules and put
// at the top as one comment, deduplicated (most share one text).
import {build} from 'esbuild';
import {readFileSync, existsSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {fileURLToPath} from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));

const result = await build({
  entryPoints: [join(here, 'src/main.js')],
  bundle: true,
  minify: !process.env.DEV,     // DEV=1 node build.mjs: readable stack traces while debugging
  format: 'iife',
  target: ['es2020'],
  metafile: true,
  write: false,
  legalComments: 'none',
  logLevel: 'warning',
});

// Which packages actually made it in, from the files esbuild pulled in.
const pkgs = new Set();
for (const file of Object.keys(result.metafile.inputs)) {
  const m = /node_modules\/((?:@[^/]+\/)?[^/]+)\//.exec(file);
  if (m) pkgs.add(m[1]);
}

const byText = new Map();
for (const p of [...pkgs].sort()) {
  const dir = join(here, 'node_modules', p);
  const lic = ['LICENSE', 'LICENSE.md', 'LICENSE.txt'].map(f => join(dir, f)).find(existsSync);
  if (!lic) throw new Error(`${p} has no LICENSE file; check it before shipping it in firmware`);
  const text = readFileSync(lic, 'utf8').trim();
  const {version} = JSON.parse(readFileSync(join(dir, 'package.json'), 'utf8'));
  if (!byText.has(text)) byText.set(text, []);
  byText.get(text).push(`${p}@${version}`);
}

let banner = '/*! Lunette dev server editor. Bundles:\n';
for (const [text, names] of byText) {
  banner += '\n' + names.join(', ') + '\n\n' + text.replace(/\*\//g, '* /') + '\n';
}
banner += '*/\n';

const js = banner + result.outputFiles[0].text;
const {writeFileSync, mkdirSync} = await import('node:fs');
mkdirSync(join(here, 'dist'), {recursive: true});
writeFileSync(join(here, 'dist/editor.js'), js);
console.log(`dist/editor.js: ${js.length} bytes, ${pkgs.size} packages, ${byText.size} licence text(s)`);
