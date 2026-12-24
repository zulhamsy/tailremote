import test from 'node:test';
import assert from 'node:assert/strict';

function createTarget() {
  const listeners = new Map();
  return {
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type).add(fn);
    },
    removeEventListener(type, fn) {
      listeners.get(type)?.delete(fn);
    },
    dispatchEvent(event) {
      for (const fn of listeners.get(event.type) || []) fn(event);
    },
  };
}

function makeKeyEvent(type, { key = '', code = '', location = 0, repeat = false, keyCode = 0, shiftKey = false, ctrlKey = false, altKey = false, metaKey = false, target = null } = {}) {
  return {
    type,
    key,
    code,
    location,
    repeat,
    keyCode,
    shiftKey,
    ctrlKey,
    altKey,
    metaKey,
    target,
    defaultPrevented: false,
    preventDefault() {
      this.defaultPrevented = true;
    },
  };
}

async function setupHarness({ platform = 'linux', connectionHidden = true, panelOpen = false } = {}) {
  const prevWindow = globalThis.window;
  const prevDocument = globalThis.document;
  const prevNavigator = globalThis.navigator;
  const prevPerf = globalThis.performance;

  const win = createTarget();
  const doc = createTarget();
  const body = {};
  const documentElement = {};
  const connectionEl = { hidden: connectionHidden };
  const panelEl = { open: panelOpen };
  const stage = Object.assign(createTarget(), {
    focused: false,
    focus() {
      this.focused = true;
      doc.activeElement = stage;
    },
    contains(node) {
      return node === stage;
    },
  });
  const softKeyboard = Object.assign(createTarget(), {
    value: '',
    setSelectionRange() {},
    focus() { doc.activeElement = softKeyboard; },
    blur() { if (doc.activeElement === softKeyboard) doc.activeElement = body; },
  });

  doc.body = body;
  doc.documentElement = documentElement;
  doc.activeElement = stage;
  doc.hidden = false;
  doc.getElementById = (id) => {
    if (id === 'connection') return connectionEl;
    if (id === 'panel') return panelEl;
    return null;
  };
  doc.createElement = () => Object.assign(createTarget(), { style: {}, setAttribute() {}, focus() {}, blur() {} });

  globalThis.window = win;
  globalThis.document = doc;
  Object.defineProperty(globalThis, 'navigator', {
    value: { userAgent: 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/134.0.0.0', platform: 'Win32' },
    configurable: true,
  });

  const { installInput, inputSender } = await import('../web/input.js');
  const decoder = new TextDecoder();
  const frames = [];
  const channel = Object.assign(createTarget(), {
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      const bytes = new Uint8Array(data.buffer || data, data.byteOffset || 0, data.byteLength);
      if (bytes[0] === 0x05 || bytes[0] === 0x06) {
        frames.push({
          op: bytes[0],
          mods: bytes[1],
          repeat: bytes[2],
          code: decoder.decode(bytes.subarray(4, 4 + bytes[3])),
        });
      }
    },
  });
  const send = inputSender(channel);
  const input = installInput({
    stage,
    zoom: { frame: null },
    touchViewer: false,
    touchCursor: null,
    softKeyboard,
    send,
    cancelPending: () => {},
    mode: () => 'direct',
    getHost: () => ({ platform }),
    getSwapCtrlCmd: () => false,
  });

  const takeFrames = () => frames.splice(0);
  const cleanup = () => {
    send.cancelPending();
    if (prevWindow === undefined) delete globalThis.window;
    else globalThis.window = prevWindow;
    if (prevDocument === undefined) delete globalThis.document;
    else globalThis.document = prevDocument;
    if (prevNavigator === undefined) delete globalThis.navigator;
    else Object.defineProperty(globalThis, 'navigator', { value: prevNavigator, configurable: true });
    if (prevPerf !== undefined) globalThis.performance = prevPerf;
  };

  return { win, doc, stage, body, connectionEl, panelEl, channel, input, takeFrames, cleanup };
}

test('empty-code and Unidentified Right Shift emit ShiftRight with active shift modifier and release cleanly', async () => {
  const h = await setupHarness();
  try {
    for (const rawCode of ['', 'Unidentified']) {
      h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: rawCode, location: 2, shiftKey: true }));
      h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'A', code: 'KeyA', shiftKey: true }));
      h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'A', code: 'KeyA', shiftKey: true }));
      h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: rawCode, location: 2, shiftKey: false }));
      h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
      h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));

      assert.deepEqual(h.takeFrames(), [
        { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
        { op: 0x05, mods: 1, repeat: 0, code: 'KeyA' },
        { op: 0x06, mods: 1, repeat: 0, code: 'KeyA' },
        { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
        { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
        { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
      ]);
    }
  } finally {
    h.cleanup();
  }
});

test('empty-code Shift respects location 1/0, repeat stability, and degraded keyup location 0', async () => {
  const h = await setupHarness();
  try {
    // location 1 -> ShiftLeft
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 1, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);

    // location 0 when idle -> ShiftLeft, repeat stays on ShiftLeft
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);

    // location 2 down -> location 0 repeat -> location 0 degraded keyup cleanly releases ShiftRight
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // location 0 down -> location 2 repeat -> location 2 release preserves original ShiftLeft and releases cleanly
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 2, shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
      { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
    ]);

    // location 0 down (inferred ShiftLeft) -> explicit ShiftRight repeat -> explicit ShiftRight keyup releases ShiftLeft cleanly
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
      { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
    ]);

    // explicit ShiftRight down -> empty-code location 0 repeat -> explicit ShiftRight keyup does not press ShiftLeft
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
      { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
    ]);
  } finally {
    h.cleanup();
  }
});

test('overlapping Shift holds preserve active modifier in both release orders and avoid IME collisions', async () => {
  const h = await setupHarness();
  try {
    // Normal ShiftLeft + empty-code ShiftRight (location 2), release ShiftLeft first
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 2, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // Normal ShiftLeft + empty-code Shift (location 0) resolves to ShiftRight; release ShiftLeft first then Shift
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // Empty-code Shift (location 1) + empty-code Shift (location 2) overlapping
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 2, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // Empty-code Shift (location 2) + empty-code HangulMode concurrently (no resolvedCodes collision)
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'HangulMode', code: '', keyCode: 21, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'HangulMode', code: '', keyCode: 21, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 2, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 0, code: 'Lang1' },
      { op: 0x06, mods: 1, repeat: 0, code: 'Lang1' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // Explicit ShiftRight down + empty-code loc 1 down -> degraded loc 0 up -> loc 1 up releases both cleanly
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 1, shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
      { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
    ]);

    // Inferred loc 0 ShiftLeft + new explicit ShiftLeft down keeps both distinct in both release orders
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);

    // Inferred loc 0 ShiftLeft + new empty-code loc 1 down keeps both distinct in both release orders
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 1, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);

    // Mixed release metadata: explicit ShiftLeft + code-less loc 2 -> code-less loc 0 up -> explicit ShiftRight repeat -> explicit ShiftRight up
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, repeat: true, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'a', code: 'KeyA', shiftKey: false }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'a', code: 'KeyA', shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 1, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 0, repeat: 0, code: 'KeyA' },
      { op: 0x06, mods: 0, repeat: 0, code: 'KeyA' },
    ]);

    // Two non-repeat code-less loc 0 Shift downs preserve two distinct holds until both release
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);

    // Ambiguous loc 0 release marks surviving Shift ambiguous so a subsequent ShiftLeft press stays distinct
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);
    // Ambiguous loc 0 release marks surviving Shift ambiguous even when both holds were explicit
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftLeft', location: 1, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: 'ShiftRight', location: 2, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);
  } finally {
    h.cleanup();
  }
});

test('fallbackHardwareKey, blur, visibilitychange, DataChannel close, and non-Shift empty-code drops', async () => {
  const h = await setupHarness();
  try {
    // Non-Shift empty-code events remain dropped
    for (const key of ['Control', 'Alt', 'Meta', 'a']) {
      h.stage.dispatchEvent(makeKeyEvent('keydown', { key, code: '', location: 1 }));
      h.stage.dispatchEvent(makeKeyEvent('keyup', { key, code: '', location: 1 }));
    }
    assert.deepEqual(h.takeFrames(), []);

    // fallbackHardwareKey with unclaimed focus does not leak when connection overlay or panel is open
    h.doc.activeElement = h.body;
    h.connectionEl.hidden = false;
    h.win.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, target: h.body, shiftKey: true }));
    assert.deepEqual(h.takeFrames(), []);
    h.connectionEl.hidden = true;
    h.panelEl.open = true;
    h.win.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, target: h.body, shiftKey: true }));
    assert.deepEqual(h.takeFrames(), []);
    h.panelEl.open = false;

    // fallbackHardwareKey succeeds when unclaimed and overlays closed, then stage blur releases ShiftRight
    h.win.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, target: h.body, shiftKey: true }));
    assert.equal(h.doc.activeElement, h.stage);
    h.stage.dispatchEvent({ type: 'blur' });
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // window blur and document.hidden release ShiftRight
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.win.dispatchEvent({ type: 'blur' });
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    h.doc.hidden = true;
    h.doc.dispatchEvent({ type: 'visibilitychange' });
    h.doc.hidden = false;
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftRight' },
    ]);

    // Reliable DataChannel close resets unresolved Shift without sending on closed channel
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 2, shiftKey: true }));
    assert.deepEqual(h.takeFrames(), [{ op: 0x05, mods: 1, repeat: 0, code: 'ShiftRight' }]);
    h.channel.readyState = 'closed';
    h.channel.dispatchEvent({ type: 'close' });
    assert.deepEqual(h.takeFrames(), []);
    h.channel.readyState = 'open';
    // Subsequent location 0 Shift should resolve fresh to ShiftLeft (proving unresolvedShifts was cleared)
    h.stage.dispatchEvent(makeKeyEvent('keydown', { key: 'Shift', code: '', location: 0, shiftKey: true }));
    h.stage.dispatchEvent(makeKeyEvent('keyup', { key: 'Shift', code: '', location: 0, shiftKey: false }));
    assert.deepEqual(h.takeFrames(), [
      { op: 0x05, mods: 1, repeat: 0, code: 'ShiftLeft' },
      { op: 0x06, mods: 0, repeat: 0, code: 'ShiftLeft' },
    ]);
  } finally {
    h.cleanup();
  }
});
