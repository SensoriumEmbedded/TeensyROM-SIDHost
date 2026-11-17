// SPDX-License-Identifier: MIT
//
// Finds the TeensyROM checkout this host builds against. The host overlays its sketch onto the
// core's minimal sketch and includes the core's Common/ headers, so a build needs that tree.
// Set TR_CORE to its root.
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';

export function coreRoot() {
  const given = process.env.TR_CORE;
  if (!given) throw new Error('Set TR_CORE to the TeensyROM checkout to build against (see CORE_PIN for the commit this was verified on).');
  const root = path.resolve(given);
  if (!fs.existsSync(path.join(root, 'tools', 'build-firmware.mjs'))) {
    throw new Error(`TR_CORE is not a TeensyROM checkout (no tools/build-firmware.mjs): ${root}`);
  }
  return root;
}

// Says so when the core is not at CORE_PIN: the build goes ahead, but it is not the pairing the
// host was verified with, and a core without the launch key or at another VM_ABI only shows on
// the board.
export function warnUnlessPinned(core, repo) {
  const pin = fs.readFileSync(path.join(repo, 'CORE_PIN'), 'utf8').trim();
  const head = spawnSync('git', ['-C', core, 'rev-parse', 'HEAD'], { encoding: 'utf8' });
  const at = head.status === 0 ? head.stdout.trim() : '';
  if (at === pin) return;
  console.warn(`warning: TR_CORE is at ${at ? at.slice(0, 8) : 'an unknown commit'}, not CORE_PIN ${pin.slice(0, 8)}`);
}
