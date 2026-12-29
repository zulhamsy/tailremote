import test from 'node:test';
import assert from 'node:assert/strict';
import {
  isPrivacyMonitor, canRemoveDisplay, canOpenInNewTab, canMatchViewerAspect, shouldShowInlineSwitcher,
} from '../web/display-switcher.js';

test('privacy monitor rows are not removable, not new-tab, not aspect-matched', () => {
  const mon = { id: 'TAILREMOTE-PRIV-1', isVirtual: true, privacyMonitor: true };
  assert.equal(isPrivacyMonitor(mon), true);
  assert.equal(canRemoveDisplay(mon), false);
  assert.equal(canOpenInNewTab(mon), false);
  assert.equal(canMatchViewerAspect(mon), false);
});

test('user virtual rows keep their existing affordances', () => {
  const v = { id: 'VIRTUAL-1', isVirtual: true };
  assert.equal(canRemoveDisplay(v), true);
  assert.equal(canOpenInNewTab(v), true);
  assert.equal(canMatchViewerAspect(v), true);
});

test('two privacy displays still show the inline switcher', () => {
  const displays = [
    { id: 'TAILREMOTE-PRIV-1', privacyMonitor: true },
    { id: 'TAILREMOTE-PRIV-2', privacyMonitor: true },
  ];
  assert.equal(shouldShowInlineSwitcher(displays, false), true);
});
