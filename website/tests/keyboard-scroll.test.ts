import test from 'node:test';
import assert from 'node:assert/strict';
import { updateScrollSurface } from '../src/repo-docs/keyboard-scroll.ts';

test('keyboard stops follow actual overflow and preserve table semantics', () => {
  const attrs = new Map();
  const node = { tagName: 'TABLE', scrollWidth: 600, clientWidth: 320,
    setAttribute: (k, v) => attrs.set(k, v), removeAttribute: k => attrs.delete(k), hasAttribute: k => attrs.has(k) };
  updateScrollSurface(node);
  assert.equal(attrs.get('tabindex'), '0');
  assert.equal(attrs.get('aria-label'), 'Scrollable data table');
  assert.equal(attrs.has('role'), false);
  node.clientWidth = 800; updateScrollSurface(node);
  assert.equal(attrs.has('tabindex'), false);
  attrs.set('aria-label', 'Save locations');
  node.clientWidth = 320; updateScrollSurface(node);
  assert.equal(attrs.get('aria-label'), 'Save locations');
  assert.equal(attrs.get('tabindex'), '0');
});
