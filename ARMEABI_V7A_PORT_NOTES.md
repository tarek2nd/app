# Winlator App (v11.3 / commit d8a1a25) — armeabi-v7a Port Notes

Upstream repository: `https://github.com/brunodev85/winlator-app`  
Base commit: `d8a1a25084afa1530e76cf2739b8aa730624b7f3` (`versionCode 34`, `versionName "11.3"`)

All 6 native C/C++ modules under `app/src/main/cpp/` (`winlator`, `vortekrenderer`, `gladiorenderer`, `virglrenderer`, `libadrenotools`, `midihandler`) were ported for 32-bit `armeabi-v7a` (ILP32 / AAPCS) while keeping full `arm64-v8a` compatibility.

## Summary of Native Fixes

1. **Build Configuration & LFS64**
   - Enabled `_FILE_OFFSET_BITS=64` for 32-bit targets in `app/src/main/cpp/CMakeLists.txt`.
   - Removed the hard `arm64-v8a`-only `FATAL_ERROR` guards in `libadrenotools/CMakeLists.txt` and `libadrenotools/lib/linkernsbypass/CMakeLists.txt`.
   - Switched `midihandler/CMakeLists.txt` from hardcoded `jniLibs/arm64-v8a` to `jniLibs/${ANDROID_ABI}`, with an automatic `WINLATOR_MIDI_STUB=1` JNI stub fallback when 32-bit FluidSynth `.so` files are absent.
   - Updated `app/build.gradle` `abiFilters` to `'armeabi-v7a'` (change to `'armeabi-v7a', 'arm64-v8a'` for a dual-ABI build).

2. **libadrenotools & linkernsbypass (ARM32 Support)**
   - Added the ARM EABI syscall number `#define __NR_memfd_create 385` (upstream only defined AArch64 `279`).
   - Added a `__loader_dlopen` resolver for `armeabi-v7a` using direct `dlsym(RTLD_DEFAULT, "__loader_dlopen")` first and bounded Thumb-2 (`BL`/`BLX`) and ARM A32 (`BL`) instruction decoding.
   - Switched hardcoded `/system/lib64/libvulkan.so` to `/system/lib/libvulkan.so` on 32-bit builds, fixed pointer-to-`uint64_t` casts, and upgraded `mmap` to `mmap64` for KGSL GPU addresses.
   - Fixed C++11 narrowing errors (`-Wc++11-narrowing`) on ILP32 in `bcenabler.cpp` and `hook/hook_impl.cpp`.
   - Guarded the raw AArch64 BCn binary patcher in `bcenabler.cpp` behind `#if defined(__aarch64__)` (returns `ADRENOTOOLS_BCN_INCOMPATIBLE` / `false` on ARM32 instead of emitting `SIGILL`, letting Vortek use its software BC decoder).
   - Hardened `elf_soname_patcher.cpp` loop typing (`size_t` instead of `ElfW(Xword)`), `MAP_FAILED`, `libFd < 0`, and zero `sh_entsize` checks.

3. **VortekRenderer (64-bit Vulkan Non-Dispatchable Handles & Alignment)**
   - On `armeabi-v7a`, Vulkan sets `VK_USE_64_BIT_PTR_DEFINES == 0`, making all 25 non-dispatchable handle types 64-bit `uint64_t` instead of 32-bit pointers.
   - Added `VkObject_fromId64`, `VkObject_toHandle64`, `VkObject_fromHandle64`, `VT_PTR_TO_NDHANDLE`, and `VT_NDHANDLE_TO_PTR` in `vk_object.h`.
   - Separated dispatchable (`void*`) and non-dispatchable (`uint64_t`) serializer helpers with `memcpy` in `vortek_serializer.h`, routed all pointer-to-handle address casts through `uintptr_t`, switched non-dispatchable ID lookups to 64-bit helpers, and wrapped unaligned 64-bit buffer dereferences in `aligned(1)` typedefs (`vt_u64_u`, `vt_i64_u`, `vt_f64_u`, etc.) to prevent ARMv7 `LDRD`/`STRD` `SIGBUS` faults.
   - Updated `destroyVkObject` and `AsyncPipelineManager` to keep full 64-bit Vulkan handles without truncation into `void*`, and boxed pending `VkPipeline` handles in heap storage inside `SparseArray64`.
   - Aligned `MemoryPool` bump allocations (`mp_alloc`) to 8 bytes for ARMv7 AAPCS compliance.
   - Replaced `NULL` with `VK_NULL_HANDLE` for `VkSurfaceKHR` serializer calls, fixed `calloc(..., sizeof(VkImage))`, fixed `format` specifiers (`PRIx64` / `PRIu64` in `texture_decoder.c`), switched `mmap` to `mmap64`, and normalized `timespec` seconds/nanoseconds in `xwindow_swapchain.c`.

4. **Winlator Core (`winlator/`)**
   - Fixed 32-bit overflow (every 4.29 s) in `time_utils.h` by widening to `uint64_t` and `1000000000ULL`.
   - Fixed `PACK32` / `UNPACK32` bitmasks (`0xffffffffULL` instead of signed 32-bit `0xffffffffl`).
   - Switched `LIBVULKAN_PATH` to `/system/lib/libvulkan.so` on 32-bit targets.
   - Changed `ArrayBuffer_putLong` / `ArrayBuffer_getLong` from 32-bit `long` to fixed-width `int64_t`, and updated `ARRAY_BUFFER_PUT_TYPE` / `ARRAY_BUFFER_GET_TYPE`, `XInputStream`, `XOutputStream`, and `murmurHash64` (`0xc6a4a7935bd1e995ULL`) to use `memcpy` for ARMv7 alignment safety.
   - Padded `ring_buffer.c` header `struct Offsets` (`reserved` + `uint64_t buffer`) so the shared-memory payload stays 8-byte aligned at offset 24 (matching `arm64-v8a`).
   - Fixed `dma_utils.h` `/proc/meminfo` `sscanf` specifiers (`SCNu64`), `events.h` `CPU_PAUSE()` / `sched_yield()` / `futexTimedWait` `timespec` split, and `sysvshared_memory.c` `memfd_create` ARM syscall `385` + `ftruncate64` / `mmap64`.
   - Routed all JNI pointer <-> `jlong` conversions through `uintptr_t` across `gpu_helper.c`, `gpu_image.c`, `xconnector_epoll.c`, `xinput_stream.c`, and `xoutput_stream.c`.

5. **GladioRenderer & VirGLRenderer**
   - Fixed `glFenceSync` / `glDeleteSync` wire width in `gladiorenderer/src/request_handler.c` (`sizeof(uint64_t)` instead of `sizeof(long)`).
   - Routed pointer-to-integer casts and buffer offset math through `uintptr_t` across `gladiorenderer`.
   - Replaced private Bionic `__mmap2` with `mmap64` on Android API 21+ in `virglrenderer/src/gallium/auxiliary/os/os_mman.h`.
   - Added ARM `__NR_memfd_create` fallback (`385`) and `ftruncate64` in `virgl_server_shm.c`, and `uintptr_t` JNI casts in `virgl_server.c` and `virgl_server_renderer.c`.

6. **Java Runtime Path**
   - Updated `PulseAudioComponent.java` to pick `/system/lib` on 32-bit processes via `Process.is64Bit()`.

## External Non-C++ Requirements on Real 32-bit Hardware

- **Prebuilt native audio `.so` libs (`app/src/main/jniLibs/armeabi-v7a/`)**: Upstream ships `arm64-v8a` FluidSynth and PulseAudio binaries only. `midihandler` compiles right away using the built-in stub; add 32-bit builds of those `.so` libraries if you need MIDI/PulseAudio.
- **Guest Wine / Box86 rootfs (`app/src/main/assets/`)**: The upstream 143 MB `assets/` bundle (excluded from this lightweight archive) ships `arm64-v8a` `rootfs.tzst` and `box64`, which require a 64-bit CPU. On a 32-bit `armeabi-v7a` device, supply a 32-bit ARMhf rootfs + Box86 + 32-bit Wine build.
- **NDK**: Built for Android NDK r24 (`24.0.8215888`) and CMake `3.22.1` (as configured in `app/build.gradle`).
