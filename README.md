# GTA: San Andreas — Browser Host (WebAssembly + WebGL2)

**Live (GitHub Pages)**: https://albrys-klanky.github.io/gtasa-browser/

Запуск немодифицированного `GTA_SA.EXE` (PC v1.0 US) в браузере с использованием WebAssembly-рантайма (x86-интерпретатор + статическая рекомпиляция + Win32/D3D9/DirectSound/DirectInput/vorbisfile шимы) и рендерера D3D9 FFP → WebGL2.

> В репозитории **нет** файлов самой игры (`GTA_SA.EXE`, архивов `.img`, текстур и т. д.). Игра читается напрямую с вашего локального диска через браузер (File System Access API / `<input webkitdirectory>`) — файлы никуда не загружаются.

## Требования

- **Node.js 18+**
- **Chrome** или **Edge** (поддержка File System Access API, WebGL2 и `SharedArrayBuffer`)
- Локальная папка с **GTA: San Andreas v1.0 US** (`GTA_SA.EXE`, `models/`, `data/`, `audio/`, ...)

*(Emscripten не нужен — готовый модуль `web/public/wasm/gtasa_rt_web.wasm` уже включён в репозиторий.)*

## Быстрый старт (RU)

```bash
git clone https://github.com/albrys-klanky/gtasa-browser.git
cd gtasa-browser/web
npm install
npm run dev
```

1. Откройте URL, который выведет Vite (обычно `http://localhost:5173`).
2. Нажмите **Open Game Folder** (или **Select Folder (Fallback)**) и выберите вашу папку GTA: San Andreas (где лежит `GTA_SA.EXE`).
3. Нажмите **Boot GTA_SA.EXE (Wasm)**.
4. Для навигации используйте кнопки **Skip Splash (Enter)**, **Start New Game**, **Skip Cutscene (Space)**, **Walk Forward (W)** или обычное управление: `WASD` / стрелки, мышь, `Enter`, `Space`.

## Quick Start (EN)

```bash
git clone https://github.com/albrys-klanky/gtasa-browser.git
cd gtasa-browser/web
npm install
npm run dev
```

1. Open the URL printed by Vite (usually `http://localhost:5173`).
2. Click **Open Game Folder** (or **Select Folder (Fallback)**) and select your local GTA: San Andreas v1.0 US folder containing `GTA_SA.EXE`.
3. Click **Boot GTA_SA.EXE (Wasm)**.
4. Use **Skip Splash (Enter)**, **Start New Game**, **Skip Cutscene (Space)**, and **Walk Forward (W)** — or control CJ directly with `WASD` / Arrow keys, mouse, `Enter`, and `Space`.
   All streaming reads happen locally in your browser; nothing is uploaded anywhere.
