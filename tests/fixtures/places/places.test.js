const test = require('node:test');
const assert = require('node:assert');
const { execSync, execFileSync } = require('node:child_process');
const { mkdtempSync, rmSync, writeFileSync } = require('node:fs');
const { availableParallelism, tmpdir } = require('node:os');
const { join } = require('node:path');

function withFile(use) {
  const folder = mkdtempSync(join(tmpdir(), 'places-'));
  try {
    writeFileSync(join(folder, 'a'), 'text');
    return use(join(folder, 'a')).toString();
  } finally {
    rmSync(folder, { recursive: true });
  }
}

test('copy', () => assert.equal(withFile((file) => execSync(`cat ${file}`, { stdio: 'pipe' })), 'text'));
test('pool', () => assert.ok(availableParallelism() - 1 > 0));
test('clean', () => assert.equal(withFile((file) => execFileSync('cat', [file])), 'text'));
