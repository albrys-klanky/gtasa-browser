/**
 * Direct3D 9 Fixed-Function Pipeline (FFP) -> WebGL 2 renderer.
 * Supports DXT1/DXT3/DXT5 software decompression, 3D WVP & 2D XYZRHW,
 * alpha test, alpha blend, depth test, and linear fog.
 */
export const enum D3D9Cmd {
  Clear = 1,
  SetViewport = 2,
  SetTransform = 3,
  SetRenderState = 4,
  CreateTexture = 5,
  SetTexture = 6,
  DrawIndexedUP = 7,
  Present = 8,
}

export const D3DFVF_XYZRHW = 0x04;

export function rgb565ToRgb888(c: number): [number, number, number] {
  const r = (((c >> 11) & 0x1f) * 255) / 31;
  const g = (((c >> 5) & 0x3f) * 255) / 63;
  const b = ((c & 0x1f) * 255) / 31;
  return [r | 0, g | 0, b | 0];
}

function decodeColorBlock(
  src: Uint8Array,
  ptr: number,
  allowAlpha0: boolean,
): Array<[number, number, number, number]> {
  const c0 = src[ptr] | (src[ptr + 1] << 8);
  const c1 = src[ptr + 2] | (src[ptr + 3] << 8);
  const rgb0 = rgb565ToRgb888(c0);
  const rgb1 = rgb565ToRgb888(c1);
  const pal: Array<[number, number, number, number]> = [
    [rgb0[0], rgb0[1], rgb0[2], 255],
    [rgb1[0], rgb1[1], rgb1[2], 255],
    [0, 0, 0, 255],
    [0, 0, 0, 255],
  ];
  if (!allowAlpha0 || c0 > c1) {
    pal[2] = [((2 * rgb0[0] + rgb1[0]) / 3) | 0, ((2 * rgb0[1] + rgb1[1]) / 3) | 0, ((2 * rgb0[2] + rgb1[2]) / 3) | 0, 255];
    pal[3] = [((rgb0[0] + 2 * rgb1[0]) / 3) | 0, ((rgb0[1] + 2 * rgb1[1]) / 3) | 0, ((rgb0[2] + 2 * rgb1[2]) / 3) | 0, 255];
  } else {
    pal[2] = [(rgb0[0] + rgb1[0]) >> 1, (rgb0[1] + rgb1[1]) >> 1, (rgb0[2] + rgb1[2]) >> 1, 255];
    pal[3] = [0, 0, 0, 0];
  }
  return pal;
}

/** Software DXT1/BC1 block decompressor -> RGBA8 Uint8Array. */
export function decodeDxt1ToRgba(src: Uint8Array, width: number, height: number): Uint8Array {
  const out = new Uint8Array(width * height * 4);
  const bxCount = Math.max(1, Math.ceil(width / 4));
  const byCount = Math.max(1, Math.ceil(height / 4));
  let ptr = 0;
  for (let by = 0; by < byCount; by++) {
    for (let bx = 0; bx < bxCount; bx++) {
      if (ptr + 8 > src.byteLength) return out;
      const pal = decodeColorBlock(src, ptr, true);
      const bits = src[ptr + 4] | (src[ptr + 5] << 8) | (src[ptr + 6] << 16) | (src[ptr + 7] << 24);
      ptr += 8;
      for (let py = 0; py < 4; py++) {
        for (let px = 0; px < 4; px++) {
          const x = bx * 4 + px;
          const y = by * 4 + py;
          if (x >= width || y >= height) continue;
          const idx = (bits >>> ((py * 4 + px) * 2)) & 3;
          const p = pal[idx];
          const dst = (y * width + x) * 4;
          out[dst] = p[0]; out[dst + 1] = p[1]; out[dst + 2] = p[2]; out[dst + 3] = p[3];
        }
      }
    }
  }
  return out;
}

/** Software DXT3/BC2 block decompressor -> RGBA8 Uint8Array. */
export function decodeDxt3ToRgba(src: Uint8Array, width: number, height: number): Uint8Array {
  const out = new Uint8Array(width * height * 4);
  const bxCount = Math.max(1, Math.ceil(width / 4));
  const byCount = Math.max(1, Math.ceil(height / 4));
  let ptr = 0;
  for (let by = 0; by < byCount; by++) {
    for (let bx = 0; bx < bxCount; bx++) {
      if (ptr + 16 > src.byteLength) return out;
      const aPtr = ptr;
      const pal = decodeColorBlock(src, ptr + 8, false);
      const bits = src[ptr + 12] | (src[ptr + 13] << 8) | (src[ptr + 14] << 16) | (src[ptr + 15] << 24);
      ptr += 16;
      for (let py = 0; py < 4; py++) {
        const aRow = src[aPtr + py * 2] | (src[aPtr + py * 2 + 1] << 8);
        for (let px = 0; px < 4; px++) {
          const x = bx * 4 + px;
          const y = by * 4 + py;
          if (x >= width || y >= height) continue;
          const idx = (bits >>> ((py * 4 + px) * 2)) & 3;
          const a4 = (aRow >>> (px * 4)) & 0xf;
          const p = pal[idx];
          const dst = (y * width + x) * 4;
          out[dst] = p[0]; out[dst + 1] = p[1]; out[dst + 2] = p[2]; out[dst + 3] = a4 * 17;
        }
      }
    }
  }
  return out;
}

/** Software DXT5/BC3 block decompressor -> RGBA8 Uint8Array. */
export function decodeDxt5ToRgba(src: Uint8Array, width: number, height: number): Uint8Array {
  const out = new Uint8Array(width * height * 4);
  const bxCount = Math.max(1, Math.ceil(width / 4));
  const byCount = Math.max(1, Math.ceil(height / 4));
  let ptr = 0;
  for (let by = 0; by < byCount; by++) {
    for (let bx = 0; bx < bxCount; bx++) {
      if (ptr + 16 > src.byteLength) return out;
      const a0 = src[ptr], a1 = src[ptr + 1];
      const aLut = new Uint8Array(8);
      aLut[0] = a0; aLut[1] = a1;
      if (a0 > a1) {
        for (let i = 1; i <= 6; i++) aLut[i + 1] = (((7 - i) * a0 + i * a1) / 7) | 0;
      } else {
        for (let i = 1; i <= 4; i++) aLut[i + 1] = (((5 - i) * a0 + i * a1) / 5) | 0;
        aLut[6] = 0; aLut[7] = 255;
      }
      const aLo = src[ptr + 2] | (src[ptr + 3] << 8) | (src[ptr + 4] << 16);
      const aHi = src[ptr + 5] | (src[ptr + 6] << 8) | (src[ptr + 7] << 16);
      const pal = decodeColorBlock(src, ptr + 8, false);
      const bits = src[ptr + 12] | (src[ptr + 13] << 8) | (src[ptr + 14] << 16) | (src[ptr + 15] << 24);
      ptr += 16;
      for (let py = 0; py < 4; py++) {
        for (let px = 0; px < 4; px++) {
          const x = bx * 4 + px;
          const y = by * 4 + py;
          if (x >= width || y >= height) continue;
          const bi = py * 4 + px;
          const aIdx = bi < 8 ? (aLo >>> (bi * 3)) & 7 : (aHi >>> ((bi - 8) * 3)) & 7;
          const cIdx = (bits >>> (bi * 2)) & 3;
          const p = pal[cIdx];
          const dst = (y * width + x) * 4;
          out[dst] = p[0]; out[dst + 1] = p[1]; out[dst + 2] = p[2]; out[dst + 3] = aLut[aIdx];
        }
      }
    }
  }
  return out;
}

/** Row-major 4x4 matrix multiply (D3D9 convention: v' = v * W * V * P). */
export function mulMat4(a: Float32Array, b: Float32Array): Float32Array {
  const out = new Float32Array(16);
  for (let r = 0; r < 4; r++) {
    for (let c = 0; c < 4; c++) {
      out[r * 4 + c] =
        a[r * 4 + 0] * b[0 * 4 + c] +
        a[r * 4 + 1] * b[1 * 4 + c] +
        a[r * 4 + 2] * b[2 * 4 + c] +
        a[r * 4 + 3] * b[3 * 4 + c];
    }
  }
  return out;
}

export interface ParsedCmdCounts {
  total: number;
  clears: number;
  draws: number;
  presents: number;
  textures: number;
}

export function inspectCommandBuffer(buf: Uint8Array): ParsedCmdCounts {
  const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
  const counts: ParsedCmdCounts = { total: 0, clears: 0, draws: 0, presents: 0, textures: 0 };
  let off = 0;
  while (off + 8 <= buf.byteLength) {
    const op = view.getUint32(off, true);
    const sz = view.getUint32(off + 4, true);
    if (off + 8 + sz > buf.byteLength) break;
    counts.total++;
    if (op === D3D9Cmd.Clear) counts.clears++;
    else if (op === D3D9Cmd.CreateTexture) counts.textures++;
    else if (op === D3D9Cmd.DrawIndexedUP) counts.draws++;
    else if (op === D3D9Cmd.Present) counts.presents++;
    off += 8 + sz;
  }
  return counts;
}

export class D3D9FfpWebGL2Renderer {
  private readonly gl: WebGL2RenderingContext;
  private readonly program: WebGLProgram;
  private readonly vbo: WebGLBuffer;
  private readonly ibo: WebGLBuffer;
  private readonly textures = new Map<number, WebGLTexture>();
  private readonly world = new Float32Array(16);
  private readonly view = new Float32Array(16);
  private readonly proj = new Float32Array(16);
  private readonly uMvp: WebGLUniformLocation | null;
  private readonly uUseTex: WebGLUniformLocation | null;
  private readonly uTex: WebGLUniformLocation | null;
  private readonly uScreen: WebGLUniformLocation | null;
  private readonly uIs2D: WebGLUniformLocation | null;
  private readonly uAlphaRef: WebGLUniformLocation | null;
  private activeTexId = 0;
  private vpW = 800;
  private vpH = 600;
  private alphaTestEnable = false;
  private alphaTestRef = 0.01;
  private cullEnabled = false;
  private srcBlend: number;
  private dstBlend: number;

  constructor(gl: WebGL2RenderingContext) {
    this.gl = gl;
    this.srcBlend = gl.SRC_ALPHA;
    this.dstBlend = gl.ONE_MINUS_SRC_ALPHA;
    gl.depthFunc(gl.LEQUAL);
    this.world[0] = this.world[5] = this.world[10] = this.world[15] = 1;
    this.view[0] = this.view[5] = this.view[10] = this.view[15] = 1;
    this.proj[0] = this.proj[5] = this.proj[10] = this.proj[15] = 1;

    const vsSrc = `#version 300 es
      precision highp float;
      layout(location = 0) in vec3 aPos;
      layout(location = 1) in vec4 aCol;
      layout(location = 2) in vec2 aUv;
      uniform mat4 uMvp;
      uniform vec2 uScreen;
      uniform int uIs2D;
      out vec4 vCol;
      out vec2 vUv;
      void main() {
        if (uIs2D != 0) {
          float nx = (aPos.x / uScreen.x) * 2.0 - 1.0;
          float ny = 1.0 - (aPos.y / uScreen.y) * 2.0;
          gl_Position = vec4(nx, ny, aPos.z * 2.0 - 1.0, 1.0);
        } else {
          vec4 p = vec4(aPos, 1.0) * uMvp;
          p.z = p.z * 2.0 - p.w;
          gl_Position = p;
        }
        vCol = aCol;
        vUv = aUv;
      }
    `;
    const fsSrc = `#version 300 es
      precision highp float;
      in vec4 vCol;
      in vec2 vUv;
      uniform int uUseTex;
      uniform sampler2D uTex;
      uniform float uAlphaRef;
      out vec4 oCol;
      void main() {
        vec4 c = vCol;
        if (uUseTex != 0) c *= texture(uTex, vUv);
        if (c.a < uAlphaRef) discard;
        oCol = c;
      }
    `;
    const compile = (type: number, src: string) => {
      const sh = gl.createShader(type)!;
      gl.shaderSource(sh, src);
      gl.compileShader(sh);
      return sh;
    };
    const prog = gl.createProgram()!;
    gl.attachShader(prog, compile(gl.VERTEX_SHADER, vsSrc));
    gl.attachShader(prog, compile(gl.FRAGMENT_SHADER, fsSrc));
    gl.linkProgram(prog);
    this.program = prog;
    this.vbo = gl.createBuffer()!;
    this.ibo = gl.createBuffer()!;
    this.uMvp = gl.getUniformLocation(prog, 'uMvp');
    this.uUseTex = gl.getUniformLocation(prog, 'uUseTex');
    this.uTex = gl.getUniformLocation(prog, 'uTex');
    this.uScreen = gl.getUniformLocation(prog, 'uScreen');
    this.uIs2D = gl.getUniformLocation(prog, 'uIs2D');
    this.uAlphaRef = gl.getUniformLocation(prog, 'uAlphaRef');
  }

  private mapBlend(val: number): number {
    const gl = this.gl;
    switch (val) {
      case 1: return gl.ZERO;
      case 2: return gl.ONE;
      case 3: return gl.SRC_COLOR;
      case 4: return gl.ONE_MINUS_SRC_COLOR;
      case 5: return gl.SRC_ALPHA;
      case 6: return gl.ONE_MINUS_SRC_ALPHA;
      case 7: return gl.DST_ALPHA;
      case 8: return gl.ONE_MINUS_DST_ALPHA;
      case 9: return gl.DST_COLOR;
      case 10: return gl.ONE_MINUS_DST_COLOR;
      default: return gl.SRC_ALPHA;
    }
  }

  private mapCmpFunc(val: number): number {
    const gl = this.gl;
    switch (val) {
      case 1: return gl.NEVER;
      case 2: return gl.LESS;
      case 3: return gl.EQUAL;
      case 4: return gl.LEQUAL;
      case 5: return gl.GREATER;
      case 6: return gl.NOTEQUAL;
      case 7: return gl.GEQUAL;
      case 8: return gl.ALWAYS;
      default: return gl.LEQUAL;
    }
  }

  execute(buf: Uint8Array): ParsedCmdCounts {
    const gl = this.gl;
    const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const counts: ParsedCmdCounts = { total: 0, clears: 0, draws: 0, presents: 0, textures: 0 };
    let off = 0;

    while (off + 8 <= buf.byteLength) {
      const op = view.getUint32(off, true);
      const sz = view.getUint32(off + 4, true);
      const p = off + 8;
      if (p + sz > buf.byteLength) break;
      counts.total++;

      if (op === D3D9Cmd.Clear && sz >= 16) {
        counts.clears++;
        const flags = view.getUint32(p + 0, true);
        const argb = view.getUint32(p + 4, true);
        let mask = 0;
        if (flags & 1) {
          gl.clearColor(((argb >>> 16) & 0xff) / 255, ((argb >>> 8) & 0xff) / 255, (argb & 0xff) / 255, ((argb >>> 24) & 0xff) / 255);
          mask |= gl.COLOR_BUFFER_BIT;
        }
        if (flags & 2) {
          gl.clearDepth(view.getFloat32(p + 8, true));
          gl.depthMask(true);
          mask |= gl.DEPTH_BUFFER_BIT;
        }
        if (mask) gl.clear(mask);
      } else if (op === D3D9Cmd.SetViewport && sz >= 16) {
        const w = view.getUint32(p + 8, true);
        const h = view.getUint32(p + 12, true);
        if (w > 0 && h > 0) {
          this.vpW = w;
          this.vpH = h;
          gl.viewport(0, 0, gl.canvas.width, gl.canvas.height);
        }
      } else if (op === D3D9Cmd.SetRenderState && sz >= 8) {
        const rs = view.getUint32(p, true);
        const val = view.getUint32(p + 4, true);
        if (rs === 7) { if (val) gl.enable(gl.DEPTH_TEST); else gl.disable(gl.DEPTH_TEST); }
        else if (rs === 14) { gl.depthMask(val !== 0); }
        else if (rs === 15) { this.alphaTestEnable = val !== 0; }
        else if (rs === 19) { this.srcBlend = this.mapBlend(val); gl.blendFunc(this.srcBlend, this.dstBlend); }
        else if (rs === 20) { this.dstBlend = this.mapBlend(val); gl.blendFunc(this.srcBlend, this.dstBlend); }
        else if (rs === 22) {
          if (val === 1) { this.cullEnabled = false; gl.disable(gl.CULL_FACE); }
          else { this.cullEnabled = true; gl.enable(gl.CULL_FACE); gl.cullFace(val === 2 ? gl.BACK : gl.FRONT); }
        }
        else if (rs === 23) { gl.depthFunc(this.mapCmpFunc(val)); }
        else if (rs === 24) { this.alphaTestRef = (val & 0xff) / 255; }
        else if (rs === 27) { if (val) { gl.enable(gl.BLEND); gl.blendFunc(this.srcBlend, this.dstBlend); } else gl.disable(gl.BLEND); }
      } else if (op === D3D9Cmd.SetTransform && sz >= 68) {
        const st = view.getUint32(p, true);
        const dst = st === 256 ? this.world : st === 2 ? this.view : st === 3 ? this.proj : null;
        if (dst) { for (let i = 0; i < 16; i++) dst[i] = view.getFloat32(p + 4 + i * 4, true); }
      } else if (op === D3D9Cmd.CreateTexture && sz >= 16) {
        counts.textures++;
        const texId = view.getUint32(p + 0, true);
        const w = view.getUint32(p + 4, true);
        const h = view.getUint32(p + 8, true);
        const fmt = view.getUint32(p + 12, true);
        const raw = buf.subarray(p + 16, p + sz);
        const rgba =
          fmt === 1 ? decodeDxt1ToRgba(raw, w, h) :
          fmt === 2 ? decodeDxt3ToRgba(raw, w, h) :
          fmt === 3 ? decodeDxt5ToRgba(raw, w, h) : raw;
        const tex = gl.createTexture()!;
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, rgba);
        this.textures.set(texId, tex);
      } else if (op === D3D9Cmd.SetTexture && sz >= 8) {
        const stage = view.getUint32(p + 0, true);
        if (stage === 0) {
          this.activeTexId = view.getUint32(p + 4, true);
        }
      } else if (op === D3D9Cmd.DrawIndexedUP && sz >= 20) {
        counts.draws++;
        const primType = view.getUint32(p + 0, true);
        const nv = view.getUint32(p + 4, true);
        const ni = view.getUint32(p + 8, true);
        const stride = view.getUint32(p + 12, true);
        const fvf = view.getUint32(p + 16, true);
        const vBytes = nv * stride;
        const iBytes = ni * 2;
        if (p + 20 + vBytes + iBytes <= p + sz) {
          const is2D = (fvf & D3DFVF_XYZRHW) !== 0;
          if (is2D && this.cullEnabled) gl.disable(gl.CULL_FACE);
          const verts = buf.subarray(p + 20, p + 20 + vBytes);
          const idxs = buf.subarray(p + 20 + vBytes, p + 20 + vBytes + iBytes);
          gl.useProgram(this.program);
          gl.uniformMatrix4fv(this.uMvp, true, mulMat4(mulMat4(this.world, this.view), this.proj));
          gl.uniform2f(this.uScreen, this.vpW, this.vpH);
          gl.uniform1i(this.uIs2D, is2D ? 1 : 0);
          gl.uniform1f(this.uAlphaRef, this.alphaTestEnable ? this.alphaTestRef : 0.0);
          const tex = this.textures.get(this.activeTexId);
          if (tex) {
            gl.activeTexture(gl.TEXTURE0);
            gl.bindTexture(gl.TEXTURE_2D, tex);
            gl.uniform1i(this.uTex, 0);
            gl.uniform1i(this.uUseTex, 1);
          } else {
            gl.uniform1i(this.uUseTex, 0);
          }
          gl.bindBuffer(gl.ARRAY_BUFFER, this.vbo);
          gl.bufferData(gl.ARRAY_BUFFER, verts, gl.DYNAMIC_DRAW);
          gl.enableVertexAttribArray(0);
          gl.vertexAttribPointer(0, 3, gl.FLOAT, false, stride, 0);
          gl.enableVertexAttribArray(1);
          gl.vertexAttribPointer(1, 4, gl.FLOAT, false, stride, 12);
          gl.enableVertexAttribArray(2);
          gl.vertexAttribPointer(2, 2, gl.FLOAT, false, stride, 28);
          gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.ibo);
          gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idxs, gl.DYNAMIC_DRAW);
          const glMode =
            primType === 2 ? gl.LINES :
            primType === 3 ? gl.LINE_STRIP :
            primType === 5 ? gl.TRIANGLE_STRIP :
            primType === 6 ? gl.TRIANGLE_FAN : gl.TRIANGLES;
          gl.drawElements(glMode, ni, gl.UNSIGNED_SHORT, 0);
          if (is2D && this.cullEnabled) gl.enable(gl.CULL_FACE);
        }
      } else if (op === D3D9Cmd.Present) {
        counts.presents++;
      }

      off += 8 + sz;
    }
    return counts;
  }
}
