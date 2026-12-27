import test from 'node:test'
import assert from 'node:assert/strict'
import { labelStart } from '../src/lib/labels.js'

test('labels: next to the marker, moved left at the right edge', () => {
  assert.equal(labelStart(100, 80, 600), 106)
  assert.equal(labelStart(590, 80, 600), 520)
})
test('labels: no overlap, also when both are moved left', () => {
  assert.equal(labelStart(150, 80, 600, 186), null)
  assert.equal(labelStart(190, 80, 600, 186), 196)
  // markers 130 px apart, but the second label is pushed back over the first
  const first = labelStart(460, 80, 600)
  assert.equal(labelStart(590, 80, 600, first + 80), null)
})
