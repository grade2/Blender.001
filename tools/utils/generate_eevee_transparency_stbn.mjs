/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */

import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {readFileSync, writeFileSync} from 'node:fs';
import {fileURLToPath} from 'node:url';

// Independent implementation of Wolfe et al., Scalar Spatiotemporal Blue Noise Masks:
// https://arxiv.org/abs/2112.09629. No external implementation, data, or packages are used.
// Usage: node tools/utils/generate_eevee_transparency_stbn.mjs [--check]
const width = 64, height = 64, depth = 32;
const size = width * height * depth;
const seed = 0x6a09e667;
const startCount = size / 10 | 0;
const outputPath = fileURLToPath(new URL(
  '../../source/blender/draw/engines/eevee/eevee_transparency_stbn_data.hh', import.meta.url));

function rng(seedValue) {
  let state = seedValue;
  return () => {
    state ^= state << 13;
    state ^= state >>> 17;
    state ^= state << 5;
    return state >>> 0;
  };
}

function shuffle(values, next) {
  for (let i = values.length - 1; i > 0; i--) {
    const j = next() % (i + 1);
    [values[i], values[j]] = [values[j], values[i]];
  }
}

// Fixed 1D Gaussian taps (sigma ~1.6) keep generation integer and deterministic.
// Energy acts within an XY slice or along a single pixel's Z line, never diagonally in XYZ.
function makeKernel() {
  const gaussian = [256, 211, 117, 44, 11, 2];
  const radius = gaussian.length - 1;
  const taps = [];
  for (let dy = -radius; dy <= radius; dy++) {
    for (let dx = -radius; dx <= radius; dx++) {
      if (dx || dy) {
        taps.push([dx, dy, 0, gaussian[Math.abs(dx)] * gaussian[Math.abs(dy)]]);
      }
    }
  }
  for (let dz = -radius; dz <= radius; dz++) {
    if (dz) {
      taps.push([0, 0, dz, gaussian[0] * gaussian[Math.abs(dz)]]);
    }
  }
  return taps;
}

// Leaves are voxel indices. Absent voxels have no candidate; index breaks ties.
class Extremum {
  constructor(energy, occupied, findCluster) {
    this.energy = energy;
    this.occupied = occupied;
    this.findCluster = findCluster;
    this.tree = new Int32Array(2 * size).fill(-1);
    for (let i = 0; i < size; i++) {
      if (occupied[i] === Number(findCluster)) this.tree[size + i] = i;
    }
    for (let i = size - 1; i; i--) this.updateBranch(i);
  }

  updateBranch(i) {
    const a = this.tree[2 * i], b = this.tree[2 * i + 1];
    if (a < 0) this.tree[i] = b;
    else if (b < 0) this.tree[i] = a;
    else {
      const difference = this.energy[a] - this.energy[b];
      this.tree[i] = (this.findCluster ? difference >= 0 : difference <= 0) ? a : b;
    }
  }

  update(i) {
    let node = size + i;
    this.tree[node] = this.occupied[i] === Number(this.findCluster) ? i : -1;
    while ((node >>= 1) > 0) this.updateBranch(node);
  }

  best() {
    return this.tree[1];
  }
}

function generate() {
  const occupied = new Uint8Array(size);
  const energy = new Int32Array(size);
  const ranks = new Uint32Array(size);
  const order = Uint32Array.from({length: size}, (_, i) => i);
  shuffle(order, rng(seed));
  const kernel = makeKernel();
  const maskX = width - 1, maskY = height - 1, maskZ = depth - 1;
  const maskXY = width * height - 1;
  const trees = [];

  function flip(i, value) {
    assert.notEqual(occupied[i], value);
    occupied[i] = value;
    const x = i & maskX, y = (i & maskXY) / width | 0, z = i / (width * height) | 0;
    const sign = value ? 1 : -1;
    for (const [dx, dy, dz, weight] of kernel) {
      const j = ((z + dz) & maskZ) * width * height + ((y + dy) & maskY) * width + ((x + dx) & maskX);
      energy[j] += sign * weight;
      for (const tree of trees) tree.update(j);
    }
    for (const tree of trees) tree.update(i);
  }

  for (let i = 0; i < startCount; i++) flip(order[i], 1);
  const clusters = new Extremum(energy, occupied, true);
  const voids = new Extremum(energy, occupied, false);
  trees.push(clusters, voids);
  // Relocate a tight cluster to the largest void only while pair energy strictly decreases.
  while (true) {
    const a = clusters.best();
    const previousEnergy = energy[a];
    flip(a, 0);
    const b = voids.best();
    if (energy[b] >= previousEnergy) {
      flip(a, 1);
      break;
    }
    flip(b, 1);
  }

  // Phase I ranks the initial occupied set backwards. Phase II restores it, then fills the voids.
  trees.pop();
  for (let rank = startCount - 1; rank >= 0; rank--) {
    const i = clusters.best();
    ranks[i] = rank;
    order[rank] = i;
    flip(i, 0);
  }
  trees.pop();
  for (let i = 0; i < startCount; i++) flip(order[i], 1);
  const phase2 = new Extremum(energy, occupied, false);
  trees.push(phase2);
  for (let rank = startCount; rank < size / 2; rank++) {
    const i = phase2.best();
    ranks[i] = rank;
    flip(i, 1);
  }
  trees.pop();

  // Phase III ranks the complementary set by removing its tightest clusters.
  occupied.fill(0);
  energy.fill(0);
  const half = size / 2;
  const assigned = new Uint8Array(size);
  assigned[order[0]] = 1; // Rank zero is otherwise indistinguishable from an unassigned voxel.
  for (let i = 0; i < size; i++) {
    if (ranks[i] !== 0) assigned[i] = 1;
    if (!assigned[i]) flip(i, 1);
  }
  const phase3 = new Extremum(energy, occupied, true);
  trees.push(phase3);
  for (let rank = half; rank < size; rank++) {
    const i = phase3.best();
    ranks[i] = rank;
    flip(i, 0);
  }

  assert.equal(new Set(ranks).size, size, 'Full precision ranks must be a permutation');
  return Uint8Array.from(ranks, rank => rank / (size / 256) | 0);
}

function lowFrequencyPower(bytes, cutoff) {
  let spatial = 0, temporal = 0;
  const area = width * height;
  for (let fy = -3; fy <= 3; fy++) {
    for (let fx = 0; fx <= 3; fx++) {
      if ((!fx && fy <= 0) || fx * fx + fy * fy > 9) continue;
      const phase = Array.from({length: area}, (_, i) =>
        2 * Math.PI * (fx * (i % width) / width + fy * Math.floor(i / width) / height));
      const re = phase.map(Math.cos), im = phase.map(Math.sin);
      for (let z = 0; z < depth; z++) {
        let c = 0, s = 0;
        for (let i = 0; i < area; i++) {
          if (bytes[z * area + i] < cutoff) {
            c += re[i];
            s += im[i];
          }
        }
        spatial += c * c + s * s;
      }
    }
  }
  for (let f = 1; f <= 3; f++) {
    const phase = Array.from({length: depth}, (_, z) => 2 * Math.PI * f * z / depth);
    const re = phase.map(Math.cos), im = phase.map(Math.sin);
    for (let i = 0; i < area; i++) {
      let c = 0, s = 0;
      for (let z = 0; z < depth; z++) {
        if (bytes[z * area + i] < cutoff) {
          c += re[z];
          s += im[z];
        }
      }
      temporal += c * c + s * s;
    }
  }
  return [spatial, temporal];
}

function verify(bytes) {
  const counts = new Uint32Array(256);
  for (const value of bytes) counts[value]++;
  assert(counts.every(n => n === size / 256), 'All R8 ranks must have exactly the same count');
  const shuffled = bytes.slice();
  shuffle(shuffled, rng(0xbb67ae85));
  for (const cutoff of [26, 64, 128, 192, 230]) {
    const [spatial, temporal] = lowFrequencyPower(bytes, cutoff);
    const [whiteSpatial, whiteTemporal] = lowFrequencyPower(shuffled, cutoff);
    const spatialRatio = spatial / whiteSpatial, temporalRatio = temporal / whiteTemporal;
    const area = width * height;
    let maxCoverageError = 0;
    for (let z = 0; z < depth; z++) {
      let count = 0;
      for (let i = 0; i < area; i++) count += bytes[z * area + i] < cutoff;
      maxCoverageError = Math.max(maxCoverageError, Math.abs(count / area - cutoff / 256));
    }
    console.log('Cutoff %d: spatial/white %s, temporal/white %s, slice coverage error %s pp',
      cutoff, spatialRatio.toFixed(4), temporalRatio.toFixed(4), (100 * maxCoverageError).toFixed(3));
    assert(spatialRatio < 0.5 && temporalRatio < 0.65, 'Low frequency power too close to white noise');
    assert(maxCoverageError < 0.025, 'Per-slice coverage deviates by more than 2.5 percentage points');
  }
}

function makeHeader(bytes) {
  const hash = createHash('sha256').update(bytes).digest('hex');
  const rows = [];
  for (let i = 0; i < bytes.length; i += 16) {
    rows.push('    ' + Array.from(bytes.subarray(i, i + 16),
      x => '0x' + x.toString(16).padStart(2, '0')).join(', ') + ',');
  }
  return [
    '/* SPDX-FileCopyrightText: 2026 Blender Authors',
    ' *',
    ' * SPDX-License-Identifier: GPL-2.0-or-later */',
    '',
    '#pragma once',
    '',
    'namespace blender::eevee::transparency_stbn_data {',
    '',
    '/* Generated by tools/utils/generate_eevee_transparency_stbn.mjs.',
    ' * Scalar spatiotemporal blue noise ranks: X fastest, then Y, then temporal slice.',
    ' * SHA-256 (R8 bytes): ' + hash + ' */',
    'inline constexpr int width = ' + width + ';',
    'inline constexpr int height = ' + height + ';',
    'inline constexpr int depth = ' + depth + ';',
    '// clang-format off',
    'inline constexpr unsigned char ranks[width * height * depth] = {',
    ...rows,
    '};',
    '// clang-format on',
    '',
    '}  // namespace blender::eevee::transparency_stbn_data',
    '',
  ].join('\n');
}

const check = process.argv.slice(2);
if (check.length > 1 || (check.length === 1 && check[0] !== '--check')) {
  console.error('Usage: node tools/utils/generate_eevee_transparency_stbn.mjs [--check]');
  process.exit(2);
}
const bytes = generate();
verify(bytes);
const header = makeHeader(bytes);
if (check.length) assert.equal(readFileSync(outputPath, 'utf8'), header, 'Generated STBN header differs');
else writeFileSync(outputPath, header);
console.log('%s %d x %d x %d scalar STBN bytes (%s)', check.length ? 'Verified' : 'Wrote',
  width, height, depth, createHash('sha256').update(bytes).digest('hex'));
