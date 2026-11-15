import test from 'node:test';
import assert from 'node:assert/strict';
import { installReleaseTabs } from '../src/lib/release-tabs.ts';

test('clicks and keyboard changes produce shareable hashes and deep links restore selection', t => {
  const events = {};
  const location = { hash: '#release-rc' };
  t.mock.method(globalThis, 'setTimeout', () => 0);
  const old = Object.getOwnPropertyDescriptor(globalThis, 'window');
  Object.defineProperty(globalThis, 'window', { configurable: true, value: { location,
    history: { replaceState: (_, __, hash) => { location.hash = hash; } },
    addEventListener: (name, callback) => events[name] = callback } });
  t.after(() => old ? Object.defineProperty(globalThis, 'window', old) : delete globalThis.window);
  const tabs = ['nightly', 'rc', 'stable'].map(id => ({ id: 'tab-' + id, dataset: { releaseTab: id }, attrs: {}, events: {},
    setAttribute(k,v) { this.attrs[k] = v; }, addEventListener(k,v) { this.events[k] = v; }, focus() {} }));
  const panels = tabs.map(t => ({ id: 'release-' + t.dataset.releaseTab, setAttribute() {}, hidden: false }));
  const root = { dataset: { defaultChannel: 'nightly' }, classList: { contains: () => false, add() {} },
    querySelector: () => ({ setAttribute() {} }), querySelectorAll: q => q.includes('panel') ? panels : tabs };
  installReleaseTabs(root);
  assert.equal(tabs[1].attrs['aria-selected'], 'true');
  tabs[2].events.click({ preventDefault() {} });
  assert.equal(location.hash, '#release-stable');
  assert.equal(panels[2].hidden, false);
  tabs[2].events.keydown({ key: 'ArrowRight', preventDefault() {} });
  assert.equal(location.hash, '#release-nightly');
  location.hash = '#release-rc'; events.hashchange();
  assert.equal(panels[1].hidden, false);
  assert.equal(panels[0].hidden, true);
});
