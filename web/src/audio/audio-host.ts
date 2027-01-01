import { PCM_WORKLET_CODE } from './pcm-worklet';

export class AudioHost {
  private ctx: AudioContext | null = null;
  private node: AudioWorkletNode | null = null;
  readonly sab: SharedArrayBuffer;
  private readonly ctrl: Int32Array;
  private readonly samples: Float32Array;
  private readonly capacityFrames: number;

  constructor(capacityFrames = 16384) {
    this.capacityFrames = capacityFrames;
    this.sab = new SharedArrayBuffer(16 + capacityFrames * 2 * 4);
    this.ctrl = new Int32Array(this.sab, 0, 4);
    this.samples = new Float32Array(this.sab, 16);
    Atomics.store(this.ctrl, 0, 0);
    Atomics.store(this.ctrl, 1, 0);
    Atomics.store(this.ctrl, 2, capacityFrames);
  }

  async start(): Promise<void> {
    if (this.ctx) {
      if (this.ctx.state === 'suspended') await this.ctx.resume();
      return;
    }
    this.ctx = new AudioContext({ sampleRate: 48000, latencyHint: 'interactive' });
    const blob = new Blob([PCM_WORKLET_CODE], { type: 'application/javascript' });
    const url = URL.createObjectURL(blob);
    try {
      await this.ctx.audioWorklet.addModule(url);
    } finally {
      URL.revokeObjectURL(url);
    }
    this.node = new AudioWorkletNode(this.ctx, 'gta-pcm-processor', {
      numberOfInputs: 0,
      numberOfOutputs: 1,
      outputChannelCount: [2],
      processorOptions: { sab: this.sab },
    });
    this.node.connect(this.ctx.destination);
  }

  pushStereoFrames(interleaved: Float32Array): number {
    const frames = interleaved.length >> 1;
    let w = Atomics.load(this.ctrl, 0) >>> 0;
    const r = Atomics.load(this.ctrl, 1) >>> 0;
    let pushed = 0;
    for (let i = 0; i < frames; i++) {
      const avail = this.capacityFrames - ((w - r) >>> 0);
      if (avail <= 1) break;
      const idx = (w % this.capacityFrames) * 2;
      this.samples[idx] = interleaved[i * 2];
      this.samples[idx + 1] = interleaved[i * 2 + 1];
      w = (w + 1) >>> 0;
      pushed++;
    }
    Atomics.store(this.ctrl, 0, w | 0);
    return pushed;
  }

  async stop(): Promise<void> {
    this.node?.disconnect();
    this.node = null;
    if (this.ctx) {
      await this.ctx.close();
      this.ctx = null;
    }
  }
}
