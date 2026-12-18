# ReaderCore WebAssembly Playground

Interactive browser playground powered by `ReaderCore` compiled directly to WebAssembly with full native shaping and rasterization (`HarfBuzz`, `FreeType`, `SheenBidi`, `libunibreak`, `LunaSVG`, `PlutoVG`, and `libmobi`). Every page is painted in C++20 to an RGBA pixel buffer and copied onto an HTML `<canvas>`—zero WebView, zero DOM text layout, and zero server uploads.

Live deployment: **https://answerwisedev.github.io/ReaderCore/**

## Build Locally

Requires Emscripten (`emsdk`), CMake 3.22+, Ninja, and Python 3.9+:

```bash
emcmake cmake -S examples/wasm-playground -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-wasm --parallel
python3 examples/wasm-playground/prepare_samples.py --wasm-dir build-wasm --out dist-pages
python3 -m http.server 4173 --bind 127.0.0.1 -d dist-pages
```

Then open `http://127.0.0.1:4173/`.
