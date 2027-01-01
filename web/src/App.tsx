import { useEffect, useRef, useState } from 'react';
import { CanvasHost, FrameLimitMode, GpuStatus } from './graphics/canvas-host';
import { D3D9FfpWebGL2Renderer } from './graphics/d3d9-ffp-webgl2';
import { createAssetChannel } from './workers/asset-protocol';
import { normalizeGamePath } from './workers/path-normalizer';
import { AudioHost } from './audio/audio-host';
import { listSaveFiles, requestPersistence, SaveStorageStatus } from './storage/save-manager';
import {
  extractInstallerToOpfs,
  hasExtractedInOpfs,
  isInstallShieldInstaller,
  loadExtractedFromOpfs,
} from './storage/installshield-cab';
import type { GtaWasmModule } from './wasm/gtasa_rt_web.js';

interface MountedFile {
  path: string;
  file: File;
}

const KEY_MAP: Record<string, [number, number]> = {
  Enter: [0x0d, 0x1c],
  Space: [0x20, 0x39],
  Escape: [0x1b, 0x01],
  ArrowUp: [0x26, 0xc8],
  ArrowDown: [0x28, 0xd0],
  ArrowLeft: [0x25, 0xcb],
  ArrowRight: [0x27, 0xcd],
  Backspace: [0x08, 0x0e],
  KeyW: [0x57, 0x11],
  KeyA: [0x41, 0x1e],
  KeyS: [0x53, 0x1f],
  KeyD: [0x44, 0x20],
};

export function App() {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const hostRef = useRef<CanvasHost | null>(null);
  const workerRef = useRef<Worker | null>(null);
  const audioRef = useRef<AudioHost | null>(null);

  const [gpu, setGpu] = useState<GpuStatus>({
    backend: 'none',
    adapterInfo: 'Initializing...',
    crossOriginIsolated: self.crossOriginIsolated === true,
  });
  const [fps, setFps] = useState(0);
  const [frameLimit, setFrameLimit] = useState<FrameLimitMode>(30);
  const [fileCount, setFileCount] = useState(0);
  const [totalMb, setTotalMb] = useState(0);
  const [benchText, setBenchText] = useState('No benchmark run yet');
  const [saveStatus, setSaveStatus] = useState<SaveStorageStatus>({
    persisted: false,
    opfsAvailable: false,
    files: [],
  });
  const mountedFilesRef = useRef<MountedFile[]>([]);
  const exeFileRef = useRef<File | null>(null);
  const wasmModRef = useRef<GtaWasmModule | null>(null);
  const wasmRtRef = useRef<number>(0);
  const wasmWorkerRef = useRef<Worker | null>(null);
  const sliceWorkerRef = useRef<Worker | null>(null);
  const wasmRunningRef = useRef<boolean>(false);
  const rendererRef = useRef<D3D9FfpWebGL2Renderer | null>(null);
  const mouseButtonsRef = useRef<number>(0);
  const [wasmRunning, setWasmRunning] = useState(false);
  const [recording, setRecording] = useState(false);
  const recorderRef = useRef<MediaRecorder | null>(null);
  const recChunksRef = useRef<Blob[]>([]);
  const [installerDetected, setInstallerDetected] = useState(false);
  const [extracting, setExtracting] = useState(false);
  const [extractText, setExtractText] = useState('');
  const [hasOpfsGame, setHasOpfsGame] = useState(false);
  const [wasmStats, setWasmStats] = useState<string>('Idle');
  const [logs, setLogs] = useState<string[]>([
    `Host started | crossOriginIsolated=${String(self.crossOriginIsolated === true)}`,
  ]);

  const getWasmModule = async (): Promise<{ mod: GtaWasmModule; rt: number }> => {
    if (!wasmModRef.current) {
      const { default: factory } = await import('./wasm/gtasa_rt_web.js');
      wasmModRef.current = await factory({ locateFile: (path: string) => `${import.meta.env.BASE_URL}wasm/${path}` });
    }
    const mod = wasmModRef.current;
    if (!wasmRtRef.current) {
      wasmRtRef.current = mod._gtasa_create();
      if (!wasmRtRef.current) throw new Error('gtasa_create() returned null');
    }
    return { mod, rt: wasmRtRef.current };
  };

  const appendLog = (msg: string) => {
    const ts = new Date().toLocaleTimeString();
    setLogs((prev) => [`[${ts}] ${msg}`, ...prev].slice(0, 80));
  };

  const stopWasm = () => {
    wasmRunningRef.current = false;
    setWasmRunning(false);
    wasmWorkerRef.current?.postMessage({ type: 'stop' });
    wasmWorkerRef.current?.terminate();
    wasmWorkerRef.current = null;
    sliceWorkerRef.current?.terminate();
    sliceWorkerRef.current = null;
    hostRef.current?.setFrameCallback(null);
  };

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    canvas.width = 800;
    canvas.height = 600;
    const host = new CanvasHost(canvas, (f) => setFps(f));
    hostRef.current = host;
    let cancelled = false;
    void host.init().then((status) => {
      if (cancelled) return;
      setGpu(status);
      appendLog(`GPU backend: ${status.backend} (${status.adapterInfo})`);
      host.startIdleLoop();
    });
    void listSaveFiles().then(setSaveStatus);

    const onKeyDown = (e: KeyboardEvent) => {
      if (!wasmRunningRef.current || !wasmWorkerRef.current) return;
      const mapped = KEY_MAP[e.code];
      if (!mapped) return;
      e.preventDefault();
      wasmWorkerRef.current.postMessage({ type: 'key', vk: mapped[0], dik: mapped[1], down: 1 });
    };
    const onKeyUp = (e: KeyboardEvent) => {
      if (!wasmRunningRef.current || !wasmWorkerRef.current) return;
      const mapped = KEY_MAP[e.code];
      if (!mapped) return;
      e.preventDefault();
      wasmWorkerRef.current.postMessage({ type: 'key', vk: mapped[0], dik: mapped[1], down: 0 });
    };
    window.addEventListener('keydown', onKeyDown);
    window.addEventListener('keyup', onKeyUp);
    void hasExtractedInOpfs().then((ok) => {
      if (!cancelled) setHasOpfsGame(ok);
    });

    return () => {
      cancelled = true;
      window.removeEventListener('keydown', onKeyDown);
      window.removeEventListener('keyup', onKeyUp);
      wasmRunningRef.current = false;
      wasmWorkerRef.current?.terminate();
      wasmWorkerRef.current = null;
      sliceWorkerRef.current?.terminate();
      sliceWorkerRef.current = null;
      host.stop();
      workerRef.current?.terminate();
      void audioRef.current?.stop();
    };
  }, []);

  const mountFiles = (rawFiles: MountedFile[]) => {
    const exeRaw = rawFiles.find((f) => normalizeGamePath(f.path).endsWith('gta_sa.exe'));
    let rootPrefix = '';
    if (exeRaw) {
      const normExe = normalizeGamePath(exeRaw.path);
      const slashIdx = normExe.lastIndexOf('/');
      if (slashIdx >= 0) rootPrefix = normExe.slice(0, slashIdx + 1);
    }
    const files: MountedFile[] = rootPrefix
      ? rawFiles.map((f) => {
          const norm = normalizeGamePath(f.path);
          return {
            path: norm.startsWith(rootPrefix) ? norm.slice(rootPrefix.length) : norm,
            file: f.file,
          };
        })
      : rawFiles;

    workerRef.current?.terminate();
    const { sab } = createAssetChannel();
    const worker = new Worker(new URL('./workers/asset-worker.ts', import.meta.url), {
      type: 'module',
    });
    worker.onmessage = (ev) => {
      const m = ev.data;
      if (m.type === 'ready') {
        appendLog(`Asset Worker ready: ${m.fileCount} files mounted (4×128 KiB LRU cache)`);
      } else if (m.type === 'bench_result') {
        if (m.error) {
          setBenchText(`Error: ${m.error}`);
          appendLog(`Benchmark error: ${m.error}`);
        } else {
          const summary = `${m.mbPerSec.toFixed(1)} MB/s (${(m.bytesRead / 1048576).toFixed(1)} MiB of ${m.fileName}, hits=${m.cacheHits}, misses=${m.cacheMisses})`;
          setBenchText(summary);
          appendLog(`Asset Worker benchmark: ${summary}`);
        }
      }
    };
    worker.postMessage({ type: 'init', sab, files });
    workerRef.current = worker;

    let bytes = 0;
    mountedFilesRef.current = files;
    const exeEntry = files.find((f) => normalizeGamePath(f.path).endsWith('gta_sa.exe'));
    exeFileRef.current = exeEntry ? exeEntry.file : null;
    for (const f of files) bytes += f.file.size;
    setFileCount(files.length);
    setTotalMb(bytes / (1024 * 1024));
    const isInstaller = isInstallShieldInstaller(files);
    setInstallerDetected(isInstaller);
    appendLog(
      `Mounted ${files.length} files (${(bytes / 1048576).toFixed(1)} MiB), gta_sa.exe=${Boolean(exeEntry)}`,
    );
    if (isInstaller) {
      appendLog(
        "InstallShield DVD installer detected! Click 'Extract Installer (CAB → OPFS)' to unpack game files locally.",
      );
    }
  };

  const handleExtractInstaller = async () => {
    if (extracting) return;
    setExtracting(true);
    setExtractText('Starting extraction...');
    appendLog('Extracting essential GTA:SA files from InstallShield CAB archives into OPFS...');
    try {
      const extracted = await extractInstallerToOpfs(mountedFilesRef.current, (p) => {
        const mb = (p.bytesWritten / 1048576).toFixed(1);
        setExtractText(`Extracting ${p.currentFile} (${p.doneFiles}/${p.totalFiles}, ${mb} MiB)`);
      });
      setExtractText(`Extracted ${extracted.length} files to OPFS`);
      setHasOpfsGame(true);
      mountFiles(extracted);
      appendLog(
        `Extraction complete (${extracted.length} files saved to OPFS). Click 'Boot GTA_SA.EXE (Wasm)' to play!`,
      );
    } catch (err) {
      const msg = String(err);
      setExtractText(`Error: ${msg}`);
      appendLog(`Installer extraction failed: ${msg}`);
    } finally {
      setExtracting(false);
    }
  };

  const handleLoadOpfsGame = async () => {
    if (extracting) return;
    try {
      const extracted = await loadExtractedFromOpfs();
      if (extracted.length === 0) {
        appendLog('No extracted game found in OPFS yet.');
        setHasOpfsGame(false);
        return;
      }
      mountFiles(extracted);
      appendLog(`Loaded ${extracted.length} extracted files from OPFS. Click 'Boot GTA_SA.EXE (Wasm)' to play!`);
    } catch (err) {
      appendLog(`OPFS load failed: ${String(err)}`);
    }
  };

  const handleBootWasm = async () => {
    stopWasm();
    const gl = hostRef.current?.getGl();
    if (gl) {
      rendererRef.current = new D3D9FfpWebGL2Renderer(gl);
      gl.clearColor(0, 0, 0, 1);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    } else {
      appendLog('ERROR: WebGL2 context unavailable — cannot render D3D9 frames.');
    }
    hostRef.current?.setFrameCallback(() => {
      // Frames are driven by transferred command buffers from wasm-worker.ts
    });

    setWasmStats('Starting Worker...');
    const worker = new Worker(new URL('./workers/wasm-worker.ts', import.meta.url), {
      type: 'module',
    });
    wasmWorkerRef.current = worker;

    worker.onmessage = (ev: MessageEvent) => {
      const m = ev.data as {
        type: string;
        message?: string;
        text?: string;
        error?: string;
        buffer?: ArrayBuffer;
        gs?: number;
        pres?: number;
        insns?: number;
        mips?: number;
        apis?: number;
        d3d?: number;
        eip?: string;
        alive?: boolean;
        status?: string;
        cjPos?: [number, number, number] | null;
      };
      if (m.type === 'log' && m.message) {
        appendLog(m.message);
      } else if (m.type === 'status' && m.text) {
        setWasmStats(m.text);
      } else if (m.type === 'started') {
        wasmRunningRef.current = true;
        setWasmRunning(true);
      } else if (m.type === 'frame' && m.buffer && rendererRef.current) {
        rendererRef.current.execute(new Uint8Array(m.buffer));
      } else if (m.type === 'stats') {
        const gs = m.gs ?? 0;
        const pres = m.pres ?? 0;
        const insns = m.insns ?? 0;
        const mips = (m.mips ?? 0).toFixed(1);
        const d3d = m.d3d ?? 0;
        const eip = m.eip ?? '0';
        const cjText = m.cjPos
          ? ` | CJ=(${m.cjPos[0].toFixed(2)}, ${m.cjPos[1].toFixed(2)}, ${m.cjPos[2].toFixed(2)})`
          : '';
        setWasmStats(`GS=${gs} | Pres=${pres} | ${insns.toLocaleString()} (${mips} MIPS) | D3D9=${d3d} | 0x${eip}${cjText}`);
        if (!m.alive) {
          appendLog(`Wasm stopped: ${m.status ?? 'halted'} (GS=${gs}, Pres=${pres}, ${insns.toLocaleString()} insns, ${m.apis ?? 0} APIs, D3D9=${d3d}, EIP=0x${eip})`);
          wasmRunningRef.current = false;
          setWasmRunning(false);
        }
      } else if (m.type === 'stopped') {
        wasmRunningRef.current = false;
        setWasmRunning(false);
      } else if (m.type === 'error') {
        wasmRunningRef.current = false;
        setWasmRunning(false);
        setWasmStats(`Error: ${m.error ?? 'unknown'}`);
        appendLog(`Wasm boot error: ${m.error ?? 'unknown'}`);
      }
    };

    worker.onerror = (err) => {
      wasmRunningRef.current = false;
      setWasmRunning(false);
      setWasmStats(`Worker Error: ${err.message}`);
      appendLog(`Wasm worker error: ${err.message}`);
    };

    let sliceSab: SharedArrayBuffer | undefined;
    let slicePort: MessagePort | undefined;
    if (typeof SharedArrayBuffer !== 'undefined' && typeof Atomics !== 'undefined') {
      sliceSab = new SharedArrayBuffer(512 * 1024 + 64);
      const ch = new MessageChannel();
      const sliceWorker = new Worker(new URL('./workers/slice-fetch-worker.ts', import.meta.url), {
        type: 'module',
      });
      sliceWorkerRef.current = sliceWorker;
      sliceWorker.postMessage({ type: 'init', sab: sliceSab, port: ch.port2 }, [ch.port2]);
      slicePort = ch.port1;
    }

    const bootMsg: {
      type: 'boot';
      mountedFiles?: MountedFile[];
      sliceSab?: SharedArrayBuffer;
      slicePort?: MessagePort;
    } = { type: 'boot' };
    if (exeFileRef.current) bootMsg.mountedFiles = mountedFilesRef.current;
    if (sliceSab && slicePort) {
      bootMsg.sliceSab = sliceSab;
      bootMsg.slicePort = slicePort;
      worker.postMessage(bootMsg, [slicePort]);
    } else {
      worker.postMessage(bootMsg);
    }
  };

  const handleSkipSplash = () => {
    wasmWorkerRef.current?.postMessage({ type: 'skipSplash' });
  };

  const handleStartNewGame = () => {
    wasmWorkerRef.current?.postMessage({ type: 'startNewGame' });
  };

  const handleWalkForward = () => {
    wasmWorkerRef.current?.postMessage({ type: 'walkForward' });
  };

  const handleSkipCutscene = () => {
    wasmWorkerRef.current?.postMessage({ type: 'skipCutscene' });
  };

  const handleToggleRecord = () => {
    if (recording && recorderRef.current) {
      recorderRef.current.stop();
      return;
    }
    const canvas = canvasRef.current;
    if (!canvas) {
      appendLog('Canvas not ready for recording.');
      return;
    }
    try {
      const stream = canvas.captureStream(30);
      const mimeType =
        ['video/webm;codecs=vp9', 'video/webm;codecs=vp8', 'video/webm'].find((t) =>
          typeof MediaRecorder !== 'undefined' && MediaRecorder.isTypeSupported(t),
        ) || 'video/webm';
      recChunksRef.current = [];
      const rec = new MediaRecorder(stream, { mimeType, videoBitsPerSecond: 2_500_000 });
      rec.ondataavailable = (ev) => {
        if (ev.data && ev.data.size > 0) recChunksRef.current.push(ev.data);
      };
      rec.onstop = () => {
        const blob = new Blob(recChunksRef.current, { type: mimeType });
        const url = URL.createObjectURL(blob);
        const a = document.createElement('a');
        a.href = url;
        a.download = 'gtasa_gameplay.webm';
        document.body.appendChild(a);
        a.click();
        a.remove();
        window.setTimeout(() => URL.revokeObjectURL(url), 5000);
        appendLog(`Saved gtasa_gameplay.webm (${(blob.size / 1048576).toFixed(2)} MiB, ${mimeType})`);
        setRecording(false);
        recorderRef.current = null;
      };
      rec.start(250);
      recorderRef.current = rec;
      setRecording(true);
      appendLog(`Recording gameplay video (${mimeType}, 30 FPS)...`);
    } catch (err) {
      appendLog(`Recording failed: ${String(err)}`);
    }
  };

  const handleRunD3d9Scene = async () => {
    stopWasm();
    const gl = hostRef.current?.getGl();
    if (!gl) {
      appendLog('WebGL2 context unavailable for D3D9 FFP scene.');
      return;
    }
    try {
      setWasmStats('Starting D3D9 FFP...');
      const { mod, rt } = await getWasmModule();
      const renderer = new D3D9FfpWebGL2Renderer(gl);
      hostRef.current?.setFrameCallback((_g, _dt, angle) => {
        mod._gtasa_d3d9_emit_demo_frame(rt, angle);
        const ptr = mod._gtasa_get_cmd_buf_ptr(rt) >>> 0;
        const len = mod._gtasa_get_cmd_buf_len(rt) >>> 0;
        if (ptr && len) {
          const slice = mod.HEAPU8.subarray(ptr, ptr + len);
          renderer.execute(slice);
        }
      });
      setWasmStats('D3D9 FFP Active (DXT1 + 3D Cube)');
      appendLog('Wasm D3D9 FFP binary command buffer -> WebGL2 renderer active!');
    } catch (err) {
      setWasmStats(`Error: ${String(err)}`);
      appendLog(`D3D9 FFP error: ${String(err)}`);
    }
  };

  const handlePickDirectory = async () => {
    const w = window as Window & {
      showDirectoryPicker?: () => Promise<FileSystemDirectoryHandle>;
    };
    if (!w.showDirectoryPicker) {
      appendLog('showDirectoryPicker() unavailable; use the folder fallback input.');
      return;
    }
    try {
      const dir = await w.showDirectoryPicker();
      const collected: MountedFile[] = [];
      const walk = async (handle: FileSystemDirectoryHandle, prefix: string) => {
        const iter = handle as unknown as {
          entries: () => AsyncIterable<[string, FileSystemHandle]>;
        };
        for await (const [name, entry] of iter.entries()) {
          const rel = prefix ? `${prefix}/${name}` : name;
          if (entry.kind === 'file') {
            const fh = entry as FileSystemFileHandle;
            collected.push({ path: rel, file: await fh.getFile() });
          } else if (entry.kind === 'directory') {
            await walk(entry as FileSystemDirectoryHandle, rel);
          }
        }
      };
      await walk(dir, '');
      mountFiles(collected);
    } catch (err) {
      appendLog(`Directory picker cancelled/failed: ${String(err)}`);
    }
  };

  const handleFallbackFiles = (ev: React.ChangeEvent<HTMLInputElement>) => {
    const list = ev.target.files;
    if (!list || list.length === 0) return;
    const collected: MountedFile[] = [];
    for (let i = 0; i < list.length; i++) {
      const f = list[i];
      const rel = (f as File & { webkitRelativePath?: string }).webkitRelativePath || f.name;
      collected.push({ path: rel, file: f });
    }
    mountFiles(collected);
  };

  const handleBenchmark = () => {
    if (!workerRef.current) {
      appendLog('Mount a game folder first before benchmarking.');
      return;
    }
    setBenchText('Running...');
    workerRef.current.postMessage({ type: 'bench' });
  };

  const handleFrameLimit = (mode: FrameLimitMode) => {
    setFrameLimit(mode);
    hostRef.current?.setFrameLimit(mode);
    appendLog(`Frame limiter set to ${mode === 0 ? 'Uncapped' : `${mode} FPS`}`);
  };

  const handleTestAudio = async () => {
    if (!audioRef.current) {
      audioRef.current = new AudioHost();
    }
    await audioRef.current.start();
    const frames = 12000; // 0.25s tone @ 48 kHz
    const buf = new Float32Array(frames * 2);
    for (let i = 0; i < frames; i++) {
      const env = Math.sin((Math.PI * i) / frames);
      const s = Math.sin((2 * Math.PI * 440 * i) / 48000) * 0.12 * env;
      buf[i * 2] = s;
      buf[i * 2 + 1] = s;
    }
    audioRef.current.pushStereoFrames(buf);
    appendLog('AudioWorklet test tone pushed over SharedArrayBuffer ring buffer');
  };

  const handlePersist = async () => {
    const ok = await requestPersistence();
    const status = await listSaveFiles();
    setSaveStatus(status);
    appendLog(`Storage persistence request: ${ok}`);
  };

  return (
    <main className="shell">
      <header>
        <h1>GTA: San Andreas — Browser Host Shell</h1>
        <div className="badges">
          <span className={`badge ${gpu.crossOriginIsolated ? 'ok' : 'warn'}`}>
            COOP/COEP: {gpu.crossOriginIsolated ? 'isolated' : 'not isolated'}
          </span>
          <span className={`badge ${gpu.backend !== 'none' ? 'ok' : 'warn'}`}>
            GPU: {gpu.backend.toUpperCase()}
          </span>
          <span className="badge">FPS: {fps.toFixed(1)}</span>
          <span className="badge">Wasm: {wasmStats}</span>
        </div>
      </header>

      <section className="grid">
        <div className="card">
          <h2>Render Host ({gpu.adapterInfo})</h2>
          <canvas
            ref={canvasRef}
            onMouseMove={(e) => {
              if (!wasmRunningRef.current || !wasmWorkerRef.current) return;
              wasmWorkerRef.current.postMessage({ type: 'mouse', dx: e.movementX, dy: e.movementY, buttons: mouseButtonsRef.current });
            }}
            onMouseDown={(e) => {
              if (!wasmRunningRef.current || !wasmWorkerRef.current) return;
              mouseButtonsRef.current |= 1 << e.button;
              wasmWorkerRef.current.postMessage({ type: 'mouse', dx: 0, dy: 0, buttons: mouseButtonsRef.current });
            }}
            onMouseUp={(e) => {
              if (!wasmRunningRef.current || !wasmWorkerRef.current) return;
              mouseButtonsRef.current &= ~(1 << e.button);
              wasmWorkerRef.current.postMessage({ type: 'mouse', dx: 0, dy: 0, buttons: mouseButtonsRef.current });
            }}
          />
          <div className="controls">
            <span>Frame Limit:</span>
            {([30, 60, 0] as FrameLimitMode[]).map((m) => (
              <button
                key={m}
                className={frameLimit === m ? 'active' : ''}
                onClick={() => handleFrameLimit(m)}
              >
                {m === 0 ? 'Uncapped' : `${m} FPS`}
              </button>
            ))}
            <button onClick={() => void handleTestAudio()}>Test AudioWorklet</button>
            <button onClick={() => void handleBootWasm()}>Boot GTA_SA.EXE (Wasm)</button>
            <button onClick={handleSkipSplash} disabled={!wasmRunning}>Skip Splash (Enter)</button>
            <button onClick={handleStartNewGame} disabled={!wasmRunning}>Start New Game</button>
            <button onClick={handleSkipCutscene} disabled={!wasmRunning}>Skip Cutscene (Space)</button>
            <button onClick={handleWalkForward} disabled={!wasmRunning}>Walk Forward (W)</button>
            <button onClick={stopWasm} disabled={!wasmRunning}>Stop Wasm</button>
            <button onClick={handleToggleRecord}>{recording ? 'Stop & Save Video' : 'Record Video'}</button>
            <button onClick={() => void handleRunD3d9Scene()}>Run Wasm D3D9 FFP Scene</button>
          </div>
        </div>

        <div className="card">
          <h2>Asset Streaming &amp; Storage</h2>
          <div className="controls">
            <button onClick={() => void handlePickDirectory()}>Open Game Folder</button>
            <label className="file-btn">
              Select Folder (Fallback)
              <input
                type="file"
                multiple
                webkitdirectory=""
                onChange={handleFallbackFiles}
              />
            </label>
            <button onClick={() => void handleExtractInstaller()} disabled={!installerDetected || extracting}>
              {extracting ? 'Extracting...' : 'Extract Installer (CAB → OPFS)'}
            </button>
            <button onClick={() => void handleLoadOpfsGame()} disabled={!hasOpfsGame || extracting}>
              Load Extracted (OPFS)
            </button>
            <button onClick={handleBenchmark} disabled={fileCount === 0}>
              Benchmark Worker
            </button>
            <button onClick={() => void handlePersist()}>Persist OPFS</button>
          </div>
          {extractText && (
            <div style={{ fontSize: '0.85rem', color: '#8b949e', margin: '0.4rem 0' }}>{extractText}</div>
          )}

          <div className="stats">
            <div className="stat">
              <span>Mounted Files</span>
              <strong>{fileCount}</strong>
            </div>
            <div className="stat">
              <span>Total Size</span>
              <strong>{totalMb.toFixed(1)} MiB</strong>
            </div>
            <div className="stat">
              <span>OPFS / Saves</span>
              <strong>
                {saveStatus.opfsAvailable ? `${saveStatus.files.length} files` : 'unavailable'} (
                {saveStatus.persisted ? 'persisted' : 'temp'})
              </strong>
            </div>
            <div className="stat">
              <span>Benchmark</span>
              <strong>{benchText}</strong>
            </div>
          </div>

          <h2>Runtime Log</h2>
          <pre className="log">{logs.join('\n')}</pre>
        </div>
      </section>
    </main>
  );
}
