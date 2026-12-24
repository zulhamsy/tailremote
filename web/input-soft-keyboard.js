export const modifierBits = {
  ShiftLeft: 1,
  ShiftRight: 1,
  ControlLeft: 2,
  ControlRight: 2,
  AltLeft: 4,
  AltRight: 4,
  MetaLeft: 8,
  MetaRight: 8,
};
export const swapCodes = {
  ControlLeft: 'MetaLeft',
  ControlRight: 'MetaRight',
  MetaLeft: 'ControlLeft',
  MetaRight: 'ControlRight',
};
export const isMetaCode = (code) => code === 'MetaLeft' || code === 'MetaRight';
export const swapModBits = (flags) => (flags & ~10) | ((flags & 2) << 2) | ((flags & 8) >> 2);

export function canSwapCtrlCmd(hostPlatform, touchViewer = false) {
  if (touchViewer || !hostPlatform) return false;
  const ua = typeof navigator !== 'undefined' ? (navigator.userAgent || '') : '';
  const plat = typeof navigator !== 'undefined' ? (navigator.platform || ua) : '';
  if (/iPhone|iPad|iPod|Android/i.test(ua)) return false;
  return /Mac/i.test(plat) ? (hostPlatform === 'windows' || hostPlatform === 'linux') : hostPlatform === 'macos';
}

export function isClipboardShortcut(code, mods) {
  if (!((((mods & 8) && !(mods & 1)) || (mods & 2)) && !(mods & 4))) return null;
  if (code === 'KeyV') return 'paste';
  if (code === 'KeyC' || code === 'KeyX') return 'copy';
  return null;
}

// Maps a single soft-keyboard character to a DOM key code when it should be
// forwarded as a key chord (so latched modifiers apply) rather than as text.
// Android reserves modifier+Space for its own layout switch, so a hardware
// keyboard never delivers that keydown; routing it here lets Super+Space work.
function charToKeyCode(value) {
  if (value.length !== 1) return '';
  const ch = value;
  if (ch === ' ') return 'Space';
  if (ch >= 'a' && ch <= 'z') return 'Key' + ch.toUpperCase();
  if (ch >= 'A' && ch <= 'Z') return 'Key' + ch;
  if (ch >= '0' && ch <= '9') return 'Digit' + ch;
  return '';
}

const hangulDegradedKeys = new Set(['', 'HangulMode', 'Process', 'Unidentified', 'Alt', 'AltGraph']);
const hangulDegradedKeyCodes = new Set([21, 18, 229]);
const imeKeyCodes = new Map([
  ['HangulMode', 'Lang1'],
  ['HanjaMode', 'Lang2'],
  ['KanaMode', 'KanaMode'],
  ['Hiragana', 'KanaMode'],
  ['Katakana', 'KanaMode'],
  ['HiraganaKatakana', 'KanaMode'],
  ['Convert', 'Convert'],
  ['NonConvert', 'NonConvert'],
  ['Eisu', 'Lang2'],
  ['Alphanumeric', 'Lang2'],
]);

export function createKeyCodeResolver(held) {
  const resolvedCodes = new Map();
  const unresolvedShifts = new Map();

  function rawKeyCode(event) {
    return event.code && event.code !== 'Unidentified' ? event.code : '';
  }

  function isUnresolvedShift(raw, event) {
    return !raw && event.key === 'Shift';
  }

  function resolveStaticCode(raw, event) {
    if (event.key === 'HangulMode') return 'Lang1';
    return raw || imeKeyCodes.get(event.key) || '';
  }

  function matchesResolvedEntry(raw, event, entry) {
    if (!entry) return false;
    if (raw) return true;
    if (!hangulDegradedKeys.has(event.key || '')) return false;
    const kc = event.keyCode || 0;
    if (kc && kc !== entry.keyCode && !hangulDegradedKeyCodes.has(kc)) return false;
    if (event.location && entry.location && event.location !== entry.location) return false;
    return true;
  }

  function findShiftByLocation(loc) {
    let found = '';
    for (const [code, entryLoc] of unresolvedShifts) {
      if (entryLoc === loc) found = code;
    }
    return found;
  }

  function lastUnresolvedShift() {
    let found = '';
    for (const code of unresolvedShifts.keys()) found = code;
    return found;
  }

  function resolveUnresolvedShiftDown(event) {
    const loc = event.location || 0;
    if (event.repeat) {
      if (loc === 2 && (unresolvedShifts.has('ShiftRight') || held.has('ShiftRight'))) return 'ShiftRight';
      if (loc === 1 && (unresolvedShifts.has('ShiftLeft') || held.has('ShiftLeft'))) return 'ShiftLeft';
      if (unresolvedShifts.size === 1) return lastUnresolvedShift();
      const byLoc = findShiftByLocation(loc);
      if (byLoc) return byLoc;
      const hasL = held.has('ShiftLeft');
      const hasR = held.has('ShiftRight');
      if (hasL !== hasR) return hasR ? 'ShiftRight' : 'ShiftLeft';
    }
    if (loc === 2 || loc === 1) {
      const code = loc === 2 ? 'ShiftRight' : 'ShiftLeft';
      const migrated = migrateInferredShift(code, loc);
      if (migrated) return migrated;
      unresolvedShifts.set(code, loc);
      return code;
    }
    const code = held.has('ShiftLeft') && !held.has('ShiftRight') ? 'ShiftRight' : 'ShiftLeft';
    unresolvedShifts.set(code, loc);
    return code;
  }

  function migrateInferredShift(code, newLoc) {
    if ((code === 'ShiftLeft' || code === 'ShiftRight') && unresolvedShifts.get(code) === 0) {
      const other = code === 'ShiftLeft' ? 'ShiftRight' : 'ShiftLeft';
      if (!held.has(other)) {
        unresolvedShifts.delete(code);
        if (newLoc) unresolvedShifts.set(code, newLoc);
        unresolvedShifts.set(other, 0);
        return other;
      }
    }
    return '';
  }

  function matchHeldShiftFallback(code) {
    if ((code === 'ShiftLeft' || code === 'ShiftRight') && !held.has(code) && !unresolvedShifts.has(code)) {
      const other = code === 'ShiftLeft' ? 'ShiftRight' : 'ShiftLeft';
      if (unresolvedShifts.get(other) === 0 || held.has(other)) return other;
    }
    return '';
  }

  function resolveUnresolvedShiftUp(event) {
    const loc = event.location || 0;
    if (loc === 2) {
      if (unresolvedShifts.delete('ShiftRight') || held.has('ShiftRight')) return 'ShiftRight';
      if (unresolvedShifts.get('ShiftLeft') === 0 || held.has('ShiftLeft')) {
        unresolvedShifts.delete('ShiftLeft');
        return 'ShiftLeft';
      }
      return 'ShiftRight';
    }
    if (loc === 1) {
      if (unresolvedShifts.delete('ShiftLeft') || held.has('ShiftLeft')) return 'ShiftLeft';
      if (unresolvedShifts.get('ShiftRight') === 0 || held.has('ShiftRight')) {
        unresolvedShifts.delete('ShiftRight');
        return 'ShiftRight';
      }
      return 'ShiftLeft';
    }
    const code = findShiftByLocation(loc) || lastUnresolvedShift() ||
      (held.has('ShiftRight') && !held.has('ShiftLeft') ? 'ShiftRight' : 'ShiftLeft');
    unresolvedShifts.delete(code);
    const other = code === 'ShiftLeft' ? 'ShiftRight' : 'ShiftLeft';
    if (held.has(other)) unresolvedShifts.set(other, 0);
    return code;
  }

  function hasResolvedKey(event) {
    const raw = rawKeyCode(event);
    if (isUnresolvedShift(raw, event)) return true;
    if (resolveStaticCode(raw, event)) return true;
    if (event.type !== 'keyup' && !event.repeat) return false;
    return matchesResolvedEntry(raw, event, resolvedCodes.get(raw));
  }

  function resolveEvent(event, onStaleRelease) {
    const down = event.type === 'keydown';
    const raw = rawKeyCode(event);
    if (isUnresolvedShift(raw, event)) {
      return down ? resolveUnresolvedShiftDown(event) : resolveUnresolvedShiftUp(event);
    }
    if (down) {
      const entry = resolvedCodes.get(raw);
      const prev = matchesResolvedEntry(raw, event, entry) ? entry.code : undefined;
      const code = event.repeat && prev ? prev : resolveStaticCode(raw, event);
      if (!code) return '';
      if (event.repeat) {
        const fallback = matchHeldShiftFallback(code);
        if (fallback) return fallback;
      } else {
        const migrated = migrateInferredShift(code, 0);
        if (migrated) return migrated;
      }
      if (prev && prev !== code) {
        resolvedCodes.delete(raw);
        onStaleRelease?.(prev);
      }
      if (code !== raw && !(event.repeat && prev)) {
        resolvedCodes.set(raw, { code, keyCode: event.keyCode || 0, location: event.location || 0 });
      }
      return code;
    }
    const entry = resolvedCodes.get(raw);
    let code;
    if (matchesResolvedEntry(raw, event, entry)) {
      code = entry.code;
      resolvedCodes.delete(raw);
    } else {
      code = resolveStaticCode(raw, event);
    }
    if (code) {
      const fallback = matchHeldShiftFallback(code);
      if (fallback) {
        unresolvedShifts.delete(fallback);
        return fallback;
      }
      unresolvedShifts.delete(code);
    }
    return code;
  }

  function clear() {
    resolvedCodes.clear();
    unresolvedShifts.clear();
  }

  return { hasResolvedKey, resolveEvent, clear };
}

export function installSoftKeyboard({
  stage,
  softKeyboard,
  latched,
  modifiers,
  send,
  transmit,
  emitKey,
  enqueue,
  paste,
  keyTap,
  clearLatched,
  consumeLatched,
  releaseLatchedCodes,
  onBeforePaste,
  onRemoteClipboardAction,
}) {
  const spacer = '\u200b';
  let compositionTimer = 0;
  let compositionCancelled = false;

  function resetField() {
    softKeyboard.value = spacer;
    if (typeof softKeyboard.setSelectionRange === 'function') {
      softKeyboard.setSelectionRange(1, 1);
    }
  }

  function cancelSoftKeyboard() {
    compositionCancelled = true;
    if (compositionTimer) {
      clearTimeout(compositionTimer);
      compositionTimer = 0;
    }
    if (softKeyboard) resetField();
  }

  function flushText() {
    const value = softKeyboard.value.replace(/^\u200b/, '');
    if (value) {
      const code = latched.size ? charToKeyCode(value) : '';
      if (code) {
        const mods = modifiers();
        const clipAction = isClipboardShortcut(code, mods);
        if (clipAction === 'paste' && onBeforePaste) {
          const consumed = consumeLatched ? consumeLatched() : [];
          const emit = emitKey || ((action, kcode, flags) => transmit({ type: 'key', action, code: kcode, modifiers: flags, repeat: false }));
          paste(
            () => {
              emit('down', code, mods);
              emit('up', code, mods);
              if (consumed.length) releaseLatchedCodes?.(consumed, emit);
            },
            undefined,
            () => {
              if (consumed.length) releaseLatchedCodes?.(consumed, emit);
            },
          );
        } else {
          if (clipAction === 'copy' && onRemoteClipboardAction) {
            enqueue(() => onRemoteClipboardAction());
          }
          keyTap(code);
        }
      } else {
        let chunk = '';
        for (const character of value) {
          if (chunk.length + character.length > 1024) {
            send({ type: 'text', text: chunk });
            chunk = '';
          }
          chunk += character;
        }
        if (chunk) send({ type: 'text', text: chunk });
        if (latched.size) clearLatched?.();
      }
    }
    resetField();
  }

  softKeyboard.addEventListener('beforeinput', (event) => {
    if (event.isComposing) return;
    const special = {
      deleteContentBackward: 'Backspace',
      deleteContentForward: 'Delete',
      insertLineBreak: 'Enter',
      insertParagraph: 'Enter',
    }[event.inputType];
    if (special && event.cancelable) {
      event.preventDefault();
      if (special === 'Enter') {
        if (compositionTimer) {
          clearTimeout(compositionTimer);
          compositionTimer = 0;
        }
        flushText();
      }
      keyTap(special);
    }
  });
  softKeyboard.addEventListener('focus', () => {
    compositionCancelled = false;
  });
  softKeyboard.addEventListener('compositionstart', () => {
    compositionCancelled = false;
  });
  softKeyboard.addEventListener('input', (event) => {
    if (event.isComposing) return;
    if (compositionCancelled) {
      if (event.inputType === 'insertFromComposition' || event.inputType === 'insertCompositionText') {
        resetField();
        return;
      }
      compositionCancelled = false;
    }
    flushText();
  });
  softKeyboard.addEventListener('compositionend', () => {
    if (compositionCancelled) {
      resetField();
      return;
    }
    if (compositionTimer) clearTimeout(compositionTimer);
    compositionTimer = setTimeout(() => {
      compositionTimer = 0;
      if (compositionCancelled) resetField();
      else flushText();
    }, 0);
  });
  softKeyboard.addEventListener('blur', cancelSoftKeyboard);

  return {
    cancelSoftKeyboard,
    openSoftKeyboard() {
      compositionCancelled = false;
      resetField();
      softKeyboard.focus({ preventScroll: true });
    },
    closeSoftKeyboard() {
      if (document.activeElement === softKeyboard) {
        softKeyboard.blur?.();
        stage.focus({ preventScroll: true });
      }
    },
    isSoftKeyboardOpen: () => document.activeElement === softKeyboard,
  };
}
