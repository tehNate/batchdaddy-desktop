# BatchDaddy Desktop

Cross-platform **C++17 + Qt 6** desktop worker for the BatchDaddy tracker. It runs the same protocol as NPU King on Android — register, join company, heartbeat, claim tasks, verify results, earn company coins — with desktop GPU/CPU inference, Tesseract OCR, and model management.

## Features (0.1.1)

- **Tracker worker:** primary tracker `https://batch.coco.cc` with fallback `https://batch.cocoio.cc`; register/heartbeat/poll/claim/result; durable local outbox for offline results.
- **Models:** Qwen3.5-0.8B GGUF (same as NPU King) download from Hugging Face with GitHub Release mirror fallback; SHA-256 + size + GGUF-header verification; **Verify / Repair** self-heals bad downloads by deleting and re-downloading from the next mirror; custom GGUF import.
- **GPU / CPU / CUDA selectable:** Settings → Backend `Auto`, `Vulkan`, `CUDA`, or `CPU`. Vulkan works on NVIDIA/AMD/Intel on Linux and Windows; CUDA requires a CUDA-enabled build (`-DBD_ENABLE_CUDA=ON`). Backend choice, GPU name, tokens/s and latency are reported to the tracker and shown in stats.
- **OCR:** PDF pages rendered with QtPdf; Tesseract 5 OCR (`eng` traineddata bundled) for PDF and PNG/JPEG/WebP images. Desktop advertises `ocr_tesseract`, `pdf_render`.
- **Jobs:**
  - `MATMUL_I32`: deterministic verified int32 matmul (also the open never-timeout test job `open-test`, which pays 1 BATCH once per linked account on first verified completion).
  - `DOC_OCR_ANALYZE` map tasks (PDF/image → OCR + optional Qwen analysis) and reduce tasks (merge chunk analyses with Qwen).
  - `LLM_GENERATE` prompt tasks on the selected backend.
- **Tracker economics:** desktop LLM jobs are backend-weighted by default (CUDA/Vulkan 1.0×, CPU 0.5× unless company overrides); stats always recorded per backend/platform/model. Android phone document tasks remain 1.0× CPU.
- **Custom models:** import a `.gguf`, it is hashed/verified and advertised to the tracker with its SHA-256; optionally submit a manifest (`company token` in Settings + HTTPS model URL) for admin approval so company jobs can target it.

## Build

Dependencies: C++17 compiler, CMake ≥ 3.22, Qt 6.4+ (Core, Gui, Widgets, Pdf), OpenSSL, libcurl, nlohmann-json, Vulkan SDK/headers + `glslc` (for GPU build), Tesseract 5 + `eng.traineddata` at runtime (link not required; the app invokes the Tesseract CLI and bundles/auto-detects its path).

```bash
# Linux
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DLLAMA_CPP_DIR=/path/to/llama.cpp -DBD_ENABLE_VULKAN=ON -DBD_ENABLE_CUDA=OFF
cmake --build build --target batchdaddy-desktop batchdaddy-cli -j4

# Windows (PowerShell; requires Qt 6 with QtPdf, Vulkan SDK, Tesseract, vcpkg deps)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$env:QT_ROOT_DIR" -DLLAMA_CPP_DIR="C:\llama.cpp" `
  -DBD_ENABLE_VULKAN=ON -DBD_ENABLE_CUDA=OFF
cmake --build build --config Release --target batchdaddy-desktop batchdaddy-cli -j4
```

CI builds both Linux tar.gz and Windows portable ZIP artifacts in `.github/workflows/build.yml` (Qt 6.4.2 + qtpdf module, Vulkan SDK, Tesseract).

## Run

- GUI: launch `batchdaddy-desktop`, open **Settings**, fill SS58 payout address, tracker URL, company slug, backend; Save; Start worker.
- Headless CLI: `batchdaddy-cli --tracker https://batch.cocoio.cc --company batchdaddy-mainnet --payout <SS58> --backend vulkan [--models-dir DIR]`
- Diagnostics:
  - `batchdaddy-cli --print-device` — hardware/GPU/backends/OCR version
  - `batchdaddy-cli --verify-models [--vision] [--download]`
  - `batchdaddy-cli --test-ocr <file.pdf|image> [--page N --page-end M]`
  - `batchdaddy-cli --test-qwen <model.gguf> --backend cpu --prompt "Reply with exactly: OK"`
  - `batchdaddy-cli --test-api`

## Windows testing notes

- Use the portable ZIP artifact; extract to a writable folder (not Program Files).
- The build is currently **unsigned** — expect Windows SmartScreen “unknown publisher”; click More info → Run anyway.
- If Vulkan fails, set Backend to CPU in Settings or install/update GPU drivers; the worker reports backend honestly.
- Tesseract is bundled under `tesseract\` with `tessdata\eng.traineddata` beside the exes; no separate Tesseract install is needed.

## Data locations

- Config & credentials: Qt `AppDataLocation` (`%APPDATA%\CoCo\BatchDaddyDesktop` on Windows, `~/.local/share/CoCo/BatchDaddyDesktop` on Linux).
- Models: `<app data>/models` unless overridden in Settings.
- Outbox: `<app data>/outbox.json`; model registry: `models/registry.json`.
