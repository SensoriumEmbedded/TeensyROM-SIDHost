// SPDX-License-Identifier: MIT
//
// Builds the SID host extension image and packages it as a .TRH, with the core's build:
//
//   TR_CORE=<TeensyROM checkout> node tools/build-host.mjs [--out <dir>] [--tag <name>] [--force]
//
// Any further arguments go to the core's tools/build-firmware.mjs unchanged. On Windows the
// toolchain refuses long paths, so build with --out under a short folder such as C:/tr-build/.
//
// The core names the package for its own version (TeensyROM+_0.9.1_host.TRH); it is renamed
// SIDHost_<SIDHostVersion>.TRH, keeping the core's -<tag> and -dirty, and -dirty when host/ has
// uncommitted changes, so a bench build never passes for the release image.
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { coreRoot, warnUnlessPinned } from './lib/core.mjs';

const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const core = coreRoot();
warnUnlessPinned(core, repo);
const args = process.argv.slice(2);
const at = args.indexOf('--out');
// The core resolves --out from its own root, the build's working directory.
const outDir = path.resolve(core, at >= 0 && args[at + 1] ? args[at + 1] : path.join('build', 'firmware'));
const version = /#define SIDHostVersion "([^"]+)"/.exec(fs.readFileSync(path.join(repo, 'host', 'SIDHost.ino'), 'utf8'))?.[1];
if (!version) throw new Error('no SIDHostVersion in host/SIDHost.ino');
const status = spawnSync('git', ['-C', repo, 'status', '--porcelain', '--', 'host'], { encoding: 'utf8' });
const hostDirty = status.status !== 0 || status.stdout.trim() !== '';

const started = Date.now();
const run = spawnSync(process.execPath, [
  path.join(core, 'tools', 'build-firmware.mjs'),
  '--target', 'tr-plus',
  '--host-sketch', path.join(repo, 'host'),
  '--host-code-kib', '96',
  ...args,
], { cwd: core, stdio: 'inherit' });
if (run.status !== 0) process.exit(run.status ?? 1);

// With --skip-combine the core writes no package, and there is nothing to rename.
const built = fs.existsSync(outDir) ? fs.readdirSync(outDir)
  .map((name) => ({ name, match: /^TeensyROM\+_[0-9.]+(.*)_host\.TRH$/.exec(name) }))
  .filter(({ name, match }) => match && fs.statSync(path.join(outDir, name)).mtimeMs >= started - 2000) : [];
if (built.length !== 1) {
  if (built.length > 1) console.warn(`warning: ${built.length} new host packages in ${outDir}; none renamed`);
  process.exit(0);
}
const suffix = built[0].match[1] + (hostDirty && !built[0].match[1].endsWith('-dirty') ? '-dirty' : '');
const target = path.join(outDir, `SIDHost_${version}${suffix}.TRH`);
if (fs.existsSync(target) && !args.includes('--force')) {
  console.error(`${target} already exists; the build is left as ${built[0].name}. Re-run with --force to overwrite.`);
  process.exit(1);
}
fs.renameSync(path.join(outDir, built[0].name), target);
console.log(`Host package: ${target}`);
