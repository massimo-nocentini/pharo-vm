# ZstdPlugin

zstd 1.6.0 compression for the image, the first user of the asynchronous jobs of the VM core (`include/pharovm/asyncJobs.h`, the AsyncJobsPlugin). Hand-written C, protocol 1, `'ZstdPlugin 1.0'`; natively the external plugin `libZstdPlugin`, which links libPharoVMCore for the `async_*` functions (a VM without them does not load it), a builtin plugin on Emscripten. Built with `FEATURE_PLUGIN_ZSTD` (ON by default on 64-bit targets with `FEATURE_ASYNC_JOBS`).

zstd comes from `cmake/zstd.cmake`: the archive that the cairo stack pins (`cmake/cairo-stack/pins.txt`, the line `zstd 1.6.0 ...`; configure stops when the two pins differ), its SHA256 checked whatever its origin (`WASM_DEPS_DIR`, `<build>/downloads`, or GitHub), compiled from the C files of `lib/common`, `lib/compress` and `lib/decompress` into the static library `pharo_zstd`, hidden (the plugin exports no `ZSTD_` symbol), `-O3`, without the legacy formats; multithreaded natively, the x86-64 assembly of the Huffman decoder on x86-64 Linux and macOS. The licence (BSD-3-Clause, zstd's `LICENSE`) is copied next to the plugin as `LICENSE.zstd-plugin` natively, and goes into `THIRD-PARTY-NOTICES.txt` on Emscripten.

| primitive | arguments | answers |
|---|---|---|
| `primitiveInfo` | | an Array: protocol (1), `'ZstdPlugin 1.0'`, `ZSTD_versionNumber()` (10600), min level, max level (22), default level (3), max workers (min(4, CPUs); 0 on Emscripten), held bytes, the budget of held bytes (2 GiB natively, 256 MiB on Emscripten), open streams, the largest synchronous input (256 KiB), the step unit (1 MiB natively, 256 KiB on Emscripten) |

The owner of the plugin's jobs is made in `initialiseModule`, which fails on a VM whose asynchronous jobs have another protocol, and shut down in `shutdownModule`.

Tests: `tests/ci-load.st` (the CI load probe: `ZstdPlugin 1.0 zstd 10600 workers <N> ok`).
