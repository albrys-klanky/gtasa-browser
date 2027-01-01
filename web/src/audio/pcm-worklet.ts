/**
 * Inline AudioWorklet processor source reading interleaved stereo Float32 samples
 * from a SharedArrayBuffer ring buffer.
 *
 * Control Int32Array slots:
 *   [0] writeIdx (in frames)
 *   [1] readIdx  (in frames)
 *   [2] capacity (in frames)
 */
export const PCM_WORKLET_CODE = `
class GtaPcmProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const sab = options.processorOptions && options.processorOptions.sab;
    if (sab) {
      this.ctrl = new Int32Array(sab, 0, 4);
      this.samples = new Float32Array(sab, 16);
      this.capacity = Atomics.load(this.ctrl, 2) | 0;
    } else {
      this.ctrl = null;
      this.samples = null;
      this.capacity = 0;
    }
  }
  process(_inputs, outputs) {
    const out = outputs[0];
    if (!out || out.length === 0) return true;
    const chL = out[0];
    const chR = out[1] || chL;
    const frames = chL.length;

    if (!this.ctrl || !this.samples || this.capacity <= 0) {
      chL.fill(0);
      if (chR !== chL) chR.fill(0);
      return true;
    }

    let r = Atomics.load(this.ctrl, 1) >>> 0;
    const w = Atomics.load(this.ctrl, 0) >>> 0;
    const cap = this.capacity;

    for (let i = 0; i < frames; i++) {
      if (r !== w) {
        const idx = (r % cap) * 2;
        chL[i] = this.samples[idx];
        chR[i] = this.samples[idx + 1];
        r = (r + 1) >>> 0;
      } else {
        chL[i] = 0;
        chR[i] = 0;
      }
    }
    Atomics.store(this.ctrl, 1, r | 0);
    return true;
  }
}
registerProcessor('gta-pcm-processor', GtaPcmProcessor);
`;
