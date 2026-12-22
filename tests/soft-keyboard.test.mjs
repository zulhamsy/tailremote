import test from 'node:test';
import assert from 'node:assert/strict';
import { installSoftKeyboard } from '../web/input-soft-keyboard.js';

const SPACER = '\u200b';
const MOD_BITS = { ShiftLeft: 1, ControlLeft: 2, AltLeft: 4, MetaLeft: 8 };

class FakeInput {
  constructor() {
    this.listeners = new Map();
    this.value = SPACER;
  }
  addEventListener(type, fn) {
    if (!this.listeners.has(type)) this.listeners.set(type, []);
    this.listeners.get(type).push(fn);
  }
  removeEventListener(type, fn) {
    const list = this.listeners.get(type);
    if (list) this.listeners.set(type, list.filter((f) => f !== fn));
  }
  setSelectionRange() {}
  focus() {}
  blur() {}
  dispatch(type, event = {}) {
    for (const fn of this.listeners.get(type) || []) fn(event);
  }
}

function install({ latched = [] } = {}) {
  const softKeyboard = new FakeInput();
  const keyTaps = [];
  const texts = [];
  const latchedSet = new Set(latched);
  installSoftKeyboard({
    softKeyboard,
    latched: latchedSet,
    modifiers: () => {
      let mask = 0;
      for (const code of latchedSet) mask |= MOD_BITS[code] || 0;
      return mask;
    },
    send: (event) => texts.push(event),
    transmit: () => true,
    emitKey: () => true,
    enqueue: (fn) => fn(),
    paste: () => {},
    keyTap: (code) => keyTaps.push(code),
    clearLatched: () => {},
    consumeLatched: () => [],
    releaseLatchedCodes: () => {},
    onBeforePaste: undefined,
    onRemoteClipboardAction: undefined,
  });
  return { softKeyboard, keyTaps, texts };
}

function typeCharacter(value) {
  return (softKeyboard) => {
    softKeyboard.value = SPACER + value;
    softKeyboard.dispatch('input', { isComposing: false, inputType: 'insertText' });
  };
}

test('latched modifier + space emits a Space key chord instead of text', () => {
  const { softKeyboard, keyTaps, texts } = install({ latched: ['MetaLeft'] });
  typeCharacter(' ')(softKeyboard);
  assert.deepEqual(keyTaps, ['Space']);
  assert.equal(texts.length, 0);
});

test('latched modifier + letter still routes through the key-chord path', () => {
  const { softKeyboard, keyTaps, texts } = install({ latched: ['MetaLeft'] });
  typeCharacter('a')(softKeyboard);
  assert.deepEqual(keyTaps, ['KeyA']);
  assert.equal(texts.length, 0);
});

test('latched modifier + digit still routes through the key-chord path', () => {
  const { softKeyboard, keyTaps, texts } = install({ latched: ['ControlLeft'] });
  typeCharacter('1')(softKeyboard);
  assert.deepEqual(keyTaps, ['Digit1']);
  assert.equal(texts.length, 0);
});

test('space without a latched modifier is sent as text', () => {
  const { softKeyboard, keyTaps, texts } = install();
  typeCharacter(' ')(softKeyboard);
  assert.equal(keyTaps.length, 0);
  assert.deepEqual(texts, [{ type: 'text', text: ' ' }]);
});

test('multicharacter input without a latched modifier is sent as text', () => {
  const { softKeyboard, keyTaps, texts } = install();
  typeCharacter('ab')(softKeyboard);
  assert.equal(keyTaps.length, 0);
  assert.deepEqual(texts, [{ type: 'text', text: 'ab' }]);
});
