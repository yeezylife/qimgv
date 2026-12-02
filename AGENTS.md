# AGENTS.md — qimgv

Qt6 + C++23 image viewer. Single CMake project. No tests; no `.clang-format` / `.clang-tidy` files (CI passes clang-tidy checks inline).

## Build (canonical: MSYS2 CLANG64 on Windows)

> NOTE (this machine): no local build toolchain is installed (no cmake/ninja/compiler/Qt6).
> Do NOT attempt to configure or compile locally — `cmake -B build` / `cmake --build` will fail.
> Verify changes by careful code review; compilation is covered by CI (`.github/workflows/`).
> The commands below are reference-only (canonical/CI builds), not to be executed here.

**Qt 6.12+ is required.** The root `CMakeLists.txt` links `Qt6::CanvasPainter`; `ImageViewerV2` is a `QCanvasPainterWidget` and there is deliberately no QGraphicsView fallback. MSYS2 package: `mingw-w64-clang-x86_64-qt6-canvaspainter`.

Deps (clang64): `qt6-base qt6-canvaspainter qt6-svg qt6-imageformats qt6-tools kimageformats libjxl libraw lcms2 libavif libheif` + (`mpv` for `VIDEO_SUPPORT=ON`, `kwindowsystem` for `KDE_SUPPORT=ON`; strict/debug CI installs both).

```bash
# Release (matches qimgv-qt6-build.yml; VIDEO off in release, x86-64-v3 only: Haswell+)
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=23 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DVIDEO_SUPPORT=OFF -DCMAKE_PREFIX_PATH=/clang64 \
  -DCMAKE_CXX_FLAGS="-DNDEBUG -DQT_NO_DEBUG_OUTPUT -O3 -march=x86-64-v3 -flto=thin -fstrict-aliasing -fvisibility=hidden -fvisibility-inlines-hidden -ffunction-sections -fdata-sections" \
  -DCMAKE_EXE_LINKER_FLAGS="-flto=thin -Wl,-O3 -Wl,--gc-sections -Wl,--as-needed -Wl,--strip-all -Wl,--icf=all" \
  -DCMAKE_SHARED_LINKER_FLAGS="-flto=thin -Wl,-O3 -Wl,--gc-sections -Wl,--as-needed -Wl,--strip-all -Wl,--icf=all"
cmake --build build --config Release
```

- **Strict check** (`qimgv-CI-Strict-Check.yml`): Debug + `VIDEO_SUPPORT=ON` + full `-Wall … -Werror` warning set + `-DCMAKE_CXX_CLANG_TIDY` (bugprone/clang-analyzer/performance/concurrency + selected modernize/readability/misc checks). **No sanitizers.** Copy the exact flags from the workflow; don't trust abbreviated lists.
- **Runtime check** (`debug.yml`): same warning set + `-fsanitize=address,undefined`, packages the video plugin.
- No `ctest`, no test suite — verify by compiling (CI only, not on this machine).

Options: `-DVIDEO_SUPPORT=ON|OFF` (default ON; defines `USE_MPV` and builds `plugins/player_mpv`), `-DKDE_SUPPORT=ON` (default OFF; defines `USE_KDE_BLUR`, needs `KF6WindowSystem`).

## Architecture

- Entry: `qimgv/main.cpp` → `Core` (`qimgv/core.cpp|h`) orchestrates everything → `MW` main window (`qimgv/gui/mainwindow.h`). With a path argument, `main.cpp` connects `Core::firstImageReady` → `Core::showGui`, so the window appears only after the first image or directory scan settles (`State::pendingOpen`).
- `qimgv/components/`: `directorymodel` (owns `DirectoryManager`, `Loader`, `Cache`, `Scaler`), `loader/` (priority + preload pools, generation-based cancellation), `scaler/` (CPU `QImage` scaling, max 2 concurrent, latest-request-wins), `cache/` (LRU by count + byte cap, explicit keys + `rekey()`), `directorymanager/` (+ `watchers/windows/` only on WIN32; async scan + batched watcher events), `actionmanager/`, `scriptmanager/`.
- `qimgv/sourcecontainers/`: `Image` (abstract; `DocumentInfo` metadata) with `ImageStatic` / `ImageAnimated` (background decode, bounded frame window), plus `Video`, `FSEntry`, `videoformats.h`.
- `qimgv/gui/`: `centralwidget`, `mainwindow`, `contextmenu`, `viewers/` (`imageviewerv2` = `QCanvasPainterWidget`, `videoplayer` + `videoplayerinitproxy` load the mpv plugin, `documentwidget` = viewer/panel container — not a document renderer, `viewerwidget` switches image/video), `panels/`, `overlays/`, `dialogs/`, `customwidgets/`.
- `qimgv/utils/`: `actions`, `cmdoptionsrunner`, `imagefactory`, `imagelib` (rotate/crop/flip/scale), `inputmap`, `randomizer`, `script`, `sleep`, `stuff`, `wallpapersetter`, `fileoperations`, `win11window`.
- Root-level modules (not in `utils/`): `settings.*`, `themestore.*`, `shortcutbuilder.*`, `proxystyle.*`, `appversion.*`.
- `plugins/player_mpv/` is a separate `MODULE` lib (`player_mpv.dll/.so`), not linked into `qimgv`; `VideoPlayerInitProxy` runtime-loads `CreatePlayerWidget` from `<exe>/plugins` (Windows) or `../lib/qimgv`, `/usr/lib/qimgv`, `/usr/lib64/qimgv` (Linux). Windows builds use `${MPV_DIR}/include` + `${MPV_DIR}/lib/<arch>` when `MPV_DIR` is set; MSYS2 builds use the packaged mpv.
- All module sources are glued via `target_sources(qimgv PRIVATE …)` in each subdir `CMakeLists.txt`; `CMAKE_AUTOMOC/AUTORCC/AUTOUIC` are ON.

### Rendering / async pipeline

- `ImageViewerV2` paints through `QCanvasPainterWidget` / QRhi textures. For static images, `scale >= 1` samples the full-res source texture directly; `scale < 1` requests a CPU-scaled `QImage` from `Scaler` and uploads that. The full-res texture is kept while a downscaled texture is displayed, so continuous zooming does not re-upload the full image.
- Texture budget: 8192 px per dimension / 256 MB. Larger sources are downsampled before upload; there is no `QGraphicsView` / `QPixmap` fallback. `graphicsResourcesInvalidated()` drops stale `QCanvasImage` handles — do not try to `removeImage()` them.
- `ScalerRequest` carries a `QImage` snapshot plus generation and viewer token. Worker threads never touch `Image`; stale results are discarded. `ImageLib::scaledExact()` uses `Qt::IgnoreAspectRatio` because the viewer rejects frames whose size is off by even 1 px.
- `ImageAnimated` decodes on a background task with a bounded frame window; the GUI thread never calls `QImageReader::read()`. `jumpToFrame()` returns false while a frame is pending; the viewer retries (`FRAME_PENDING_RETRY_MS`).
- `DirectoryManager` scans on a worker with a scan generation; watcher events are buffered during the scan and replayed afterwards. `DirectoryModel` rekeys cache entries from the user-supplied path to the enumerated path once `loaded` fires.

## Gotchas

- **Portable layout (Windows/macOS)**: `Settings` (`qimgv/settings.cpp`) writes `conf/qimgv.ini`, `conf/savedState.ini`, `conf/theme.ini` and `cache/` next to the exe. Linux/FreeBSD use `QSettings::NativeFormat` and `GenericCacheLocation/qimgv` (with a `cacheDir` override). Don't hardcode one layout.
- **`cache/supported_formats.cache`** is keyed by `qVersion()`; CI pre-warms it by running the exe at package time and deletes `conf/` before zipping. Don't "fix" a missing cache by removing the version check.
- **Package trimming is intentional**: keep only `qjpeg qwebp qgif qico qsvg qtiff kimg_avif kimg_heif kimg_jxl` in `imageformats/`; delete `tls networkinformation generic iconengines` + `Qt6Network.dll`; ship `qt.conf` with `Prefix=. / Plugins=. / LibraryExecutables=.`. Don't re-add removed plugins.
- **`main.cpp`**: sets the Qt organization/application identity **before** creating `Settings` (otherwise `QSettings` uses the default org), clears `QT_PLUGIN_PATH` on Windows (issue #410), sets `QT_AUTO_SCREEN_SCALE_FACTOR=0`, forces `QLocale::c()` for mpv float parsing (all platforms), uses `RoundPreferFloor` HiDPI policy on Windows, and registers `ScalerRequest` / `Script` / `shared_ptr<Image>` metatypes. Preserve these.
- **Windows linking**: `dwmapi`, plus `WIN32_EXECUTABLE + /ENTRY:mainCRTStartup` (MSVC) or `-mwindows` (GCC/Clang); the Clang branch in `qimgv/CMakeLists.txt` also adds `-Wno-shift-negative-value` and `-fuse-ld=lld`. That branch **assigns** `CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS` from `$ENV{…}` rather than appending, so command-line `-D…` flags can be shadowed for the `qimgv` target — check `compile_commands.json` if optimization flags look missing.
- **Release artifacts have no video**: `qimgv-qt6-build.yml` passes `-DVIDEO_SUPPORT=OFF`, so `USE_MPV` is undefined and `player_mpv` is neither built nor shipped (the packaging copy step is a no-op).
- **Translations**: `qt_add_lupdate(qimgv TS_FILES …)` / `qt_add_lrelease` on `qimgv/res/translations/zh_CN.ts` → `build/qimgv/translations/`; `windeployqt --no-translations` so CI copies them manually. The `qimgv_lupdate` target can be invoked manually.
- **No OpenCV / scaling filters**: `ImageLib` uses Qt `SmoothTransformation` only (`scaledExact` = `IgnoreAspectRatio`); 90° rotations use `FastTransformation` / `flipped()` fast paths. Don't reintroduce filter backends.
- **Cache keys are explicit**: use `Cache::insert(key, img)` / `rekey()`; never derive the key from `img->filePath()` — after a directory scan the entry may be keyed by the enumerated path while `Image` still holds the user-supplied one.
- **Thumbnail subsystem was deliberately removed** (README breaking change) — do not reintroduce it.
- **Style**: README claims Google C++ / clang-format, but no `.clang-format` exists; match surrounding code. Keep `cxx_std_23` with `CXX_EXTENSIONS OFF`. README's "Qt 6.2+" is also stale — CMake requires 6.12.
