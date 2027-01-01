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
