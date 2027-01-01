export type GpuBackend = 'webgpu' | 'webgl2' | 'none';
export type FrameLimitMode = 30 | 60 | 0; // 0 = uncapped

export interface GpuStatus {
  backend: GpuBackend;
  adapterInfo: string;
  crossOriginIsolated: boolean;
}

export class CanvasHost {
  private canvas: HTMLCanvasElement;
  private backend: GpuBackend = 'none';
  private adapterInfo = 'Uninitialized';
  private gl: WebGL2RenderingContext | null = null;
  private gpuDevice: unknown = null;
  private rafId: number | null = null;
  private frameLimit: FrameLimitMode = 30;
  private lastFrameMs = 0;
  private fpsWindowStart = 0;
  private fpsFrames = 0;
  private currentFps = 0;
  private onFps?: (fps: number) => void;
  private program: WebGLProgram | null = null;
  private angle = 0;
  private frameCallback: ((gl: WebGL2RenderingContext, dt: number, angle: number) => void) | null = null;
  private disposed = false;

  constructor(canvas: HTMLCanvasElement, onFps?: (fps: number) => void) {
    this.canvas = canvas;
    this.onFps = onFps;
  }

  getGl(): WebGL2RenderingContext | null {
    return this.gl;
  }

  setFrameCallback(cb: ((gl: WebGL2RenderingContext, dt: number, angle: number) => void) | null): void {
    this.frameCallback = cb;
  }

  setFrameLimit(mode: FrameLimitMode): void {
    this.frameLimit = mode;
  }

  getStatus(): GpuStatus {
    return {
      backend: this.backend,
      adapterInfo: this.adapterInfo,
      crossOriginIsolated: self.crossOriginIsolated === true,
    };
  }

  async init(): Promise<GpuStatus> {
    const nav = navigator as Navigator & {
      gpu?: {
        requestAdapter: () => Promise<{
          requestDevice: () => Promise<unknown>;
          info?: { description?: string; vendor?: string; architecture?: string };
        } | null>;
      };
    };

    if (nav.gpu) {
      try {
        const adapter = await nav.gpu.requestAdapter();
        if (adapter) {
          this.gpuDevice = await adapter.requestDevice();
          this.backend = 'webgpu';
          const info = adapter.info;
          this.adapterInfo =
            [info?.vendor, info?.architecture, info?.description].filter(Boolean).join(' ') ||
            'WebGPU Adapter';
          return this.getStatus();
        }
      } catch {
        // Fall through to WebGL2
      }
    }

    const gl = this.canvas.getContext('webgl2', {
      alpha: false,
      antialias: false,
      depth: true,
      stencil: true,
      powerPreference: 'high-performance',
      preserveDrawingBuffer: true,
    });
    if (gl) {
      this.gl = gl;
      this.backend = 'webgl2';
      const dbg = gl.getExtension('WEBGL_debug_renderer_info');
      this.adapterInfo = dbg
        ? String(gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL))
        : String(gl.getParameter(gl.RENDERER));
      this.initWebGL2TestPipeline(gl);
    } else {
      this.backend = 'none';
      this.adapterInfo = 'No WebGPU or WebGL2 context available';
    }
    return this.getStatus();
  }

  private initWebGL2TestPipeline(gl: WebGL2RenderingContext): void {
    const vsSrc = `#version 300 es
      precision highp float;
      const vec2 pos[3] = vec2[3](
        vec2(0.0, 0.55),
        vec2(-0.5, -0.45),
        vec2(0.5, -0.45)
      );
      const vec3 col[3] = vec3[3](
        vec3(0.95, 0.55, 0.15),
        vec3(0.18, 0.72, 0.92),
        vec3(0.32, 0.90, 0.55)
      );
      uniform float uAngle;
      out vec3 vCol;
      void main() {
        float c = cos(uAngle);
        float s = sin(uAngle);
        vec2 p = pos[gl_VertexID];
        vec2 r = vec2(p.x * c - p.y * s, p.x * s + p.y * c);
        gl_Position = vec4(r, 0.0, 1.0);
        vCol = col[gl_VertexID];
      }
    `;
    const fsSrc = `#version 300 es
      precision highp float;
      in vec3 vCol;
      out vec4 oCol;
      void main() {
        oCol = vec4(vCol, 1.0);
      }
    `;
    const compile = (type: number, src: string) => {
      const sh = gl.createShader(type)!;
      gl.shaderSource(sh, src);
      gl.compileShader(sh);
      return sh;
    };
    const vs = compile(gl.VERTEX_SHADER, vsSrc);
    const fs = compile(gl.FRAGMENT_SHADER, fsSrc);
    const prog = gl.createProgram()!;
    gl.attachShader(prog, vs);
    gl.attachShader(prog, fs);
    gl.linkProgram(prog);
    this.program = prog;
  }

  startIdleLoop(): void {
    if (this.disposed || this.rafId !== null) return;
    this.fpsWindowStart = performance.now();
    this.lastFrameMs = this.fpsWindowStart;
    const tick = (now: number) => {
      this.rafId = requestAnimationFrame(tick);
      if (this.frameLimit > 0) {
        const minInterval = 1000 / this.frameLimit;
        if (now - this.lastFrameMs < minInterval - 0.5) return;
      }
      const dt = (now - this.lastFrameMs) / 1000;
      this.lastFrameMs = now;
      this.angle += dt * 0.8;

      if (this.gl && this.frameCallback) {
        this.frameCallback(this.gl, dt, this.angle);
      } else if (this.gl && this.program) {
        const gl = this.gl;
        gl.viewport(0, 0, this.canvas.width, this.canvas.height);
        gl.clearColor(0.06, 0.08, 0.11, 1.0);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.useProgram(this.program);
        const loc = gl.getUniformLocation(this.program, 'uAngle');
        gl.uniform1f(loc, this.angle);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
      } else if (this.backend === 'webgpu' && this.gpuDevice) {
        // WebGPU test present handled once renderer pipeline is attached
      }

      this.fpsFrames++;
      if (now - this.fpsWindowStart >= 500) {
        this.currentFps = (this.fpsFrames * 1000) / (now - this.fpsWindowStart);
        this.fpsFrames = 0;
        this.fpsWindowStart = now;
        this.onFps?.(this.currentFps);
      }
    };
    this.rafId = requestAnimationFrame(tick);
  }

  stop(): void {
    this.disposed = true;
    if (this.rafId !== null) {
      cancelAnimationFrame(this.rafId);
      this.rafId = null;
    }
  }
}
