/**
 * DirectInput-compatible keyboard, mouse (Pointer Lock delta), and gamepad manager.
 */
export const KEY_TO_DIK: Record<string, number> = {
  Escape: 0x01,
  Digit1: 0x02,
  Digit2: 0x03,
  Digit3: 0x04,
  Digit4: 0x05,
  Digit5: 0x06,
  Digit6: 0x07,
  Digit7: 0x08,
  Digit8: 0x09,
  Digit9: 0x0a,
  Digit0: 0x0b,
  Backspace: 0x0e,
  Tab: 0x0f,
  KeyQ: 0x10,
  KeyW: 0x11,
  KeyE: 0x12,
  KeyR: 0x13,
  KeyT: 0x14,
  KeyY: 0x15,
  KeyU: 0x16,
  KeyI: 0x17,
  KeyO: 0x18,
  KeyP: 0x19,
  Enter: 0x1c,
  ControlLeft: 0x1d,
  KeyA: 0x1e,
  KeyS: 0x1f,
  KeyD: 0x20,
  KeyF: 0x21,
  KeyG: 0x22,
  KeyH: 0x23,
  KeyJ: 0x24,
  KeyK: 0x25,
  KeyL: 0x26,
  ShiftLeft: 0x2a,
  KeyZ: 0x2c,
  KeyX: 0x2d,
  KeyC: 0x2e,
  KeyV: 0x2f,
  KeyB: 0x30,
  KeyN: 0x31,
  KeyM: 0x32,
  ShiftRight: 0x36,
  AltLeft: 0x38,
  Space: 0x39,
  ArrowUp: 0xc8,
  ArrowLeft: 0xcb,
  ArrowRight: 0xcd,
  ArrowDown: 0xd0,
};

export interface InputSnapshot {
  keysDown: Set<number>;
  mouseDx: number;
  mouseDy: number;
  mouseButtons: number;
  gamepadConnected: boolean;
}

export class InputManager {
  readonly keysDown = new Set<number>();
  private mouseDx = 0;
  private mouseDy = 0;
  private mouseButtons = 0;
  private target: HTMLElement | null = null;

  private readonly onKeyDown = (e: KeyboardEvent) => {
    const dik = KEY_TO_DIK[e.code];
    if (dik !== undefined) {
      this.keysDown.add(dik);
    }
  };
  private readonly onKeyUp = (e: KeyboardEvent) => {
    const dik = KEY_TO_DIK[e.code];
    if (dik !== undefined) {
      this.keysDown.delete(dik);
    }
  };
  private readonly onMouseMove = (e: MouseEvent) => {
    if (document.pointerLockElement === this.target) {
      this.mouseDx += e.movementX;
      this.mouseDy += e.movementY;
    }
  };
  private readonly onMouseDown = (e: MouseEvent) => {
    this.mouseButtons |= 1 << e.button;
  };
  private readonly onMouseUp = (e: MouseEvent) => {
    this.mouseButtons &= ~(1 << e.button);
  };

  attach(el: HTMLElement): void {
    this.target = el;
    window.addEventListener('keydown', this.onKeyDown);
    window.addEventListener('keyup', this.onKeyUp);
    window.addEventListener('mousemove', this.onMouseMove);
    el.addEventListener('mousedown', this.onMouseDown);
    window.addEventListener('mouseup', this.onMouseUp);
  }

  detach(): void {
    window.removeEventListener('keydown', this.onKeyDown);
    window.removeEventListener('keyup', this.onKeyUp);
    window.removeEventListener('mousemove', this.onMouseMove);
    this.target?.removeEventListener('mousedown', this.onMouseDown);
    window.removeEventListener('mouseup', this.onMouseUp);
    this.target = null;
  }

  consumeSnapshot(): InputSnapshot {
    const snap: InputSnapshot = {
      keysDown: new Set(this.keysDown),
      mouseDx: this.mouseDx,
      mouseDy: this.mouseDy,
      mouseButtons: this.mouseButtons,
      gamepadConnected: navigator.getGamepads?.().some(Boolean) ?? false,
    };
    this.mouseDx = 0;
    this.mouseDy = 0;
    return snap;
  }
}
