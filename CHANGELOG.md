# Changelog

All notable changes to **DarkSky Stacker** are documented in this file.

## [1.2.0] - 2026-12-24

Timings are from a 2-core x86 machine with 12 synthetic 42 MP uncompressed DNG frames, 9 of them stacked, with pass 2. They have not been measured on a phone.

### Fixed
- Good frames were rejected as blurry or trailed, and alignment could be off by tens of pixels, when the sky had a brightness gradient. Star detection now models the local sky and measures each star at full resolution.
- Satellites were never removed from stacks of up to 7 frames at the default setting.
- Sigma clipping hollowed out the cores of stars that were slightly misaligned.
- "Milky Way + Landscape" did not freeze the ground unless a mask had been painted. The horizon is now found automatically.
- Hills smeared into the sky along the horizon.
- "Export JPEG" saved the 1100 px preview. It now saves the full-size picture.
- Exports did not match the preview, because blur sizes were in preview pixels.
- A race in the thread pool could crash the app at random.
- Starting a second stack while one was running mixed the two together. Stacks now run one at a time.
- Checkpoints could be damaged or disagree with the frame list if the app was killed. They are now one file, replaced atomically.
- Frames with automatic white balance were stacked with different colours, and the white level followed each frame's brightest pixel.
- Folders with RAW and JPEG copies of each shot had both stacked.
- The system Back button closed the app from every screen.
- The sky map used magnetic north, showed positions badly near the zenith, and had stars swapped in Scorpius and Sagittarius. The Moon could be up to 2.3 degrees out.
- Android 15 stops this kind of background service after six hours. The stack now pauses and saves first.

### Faster
- Stack of 12 frames: 52 s to 9 s at 42 MP, 14 s to 3.2 s at 10 MP. Peak memory at 42 MP: 4.8 GB to 2.3 GB.
- Moving an editor dial: 1.1 s to between 0.03 and 0.2 s, on a preview with twice the pixels.
- Full-size export at 42 MP: 60 s to 3.5 s.
- New multi-threaded path for Bayer RAW files that skips LibRaw's processing. Its binned output matches LibRaw's to 0.002% on average.
- Decoded frames are kept on disk (up to 12 GB, a quarter of free space) so pass 2 does not decode again.
- Picking a folder takes one query instead of three per file.

### Added
- Tonight tab, full-resolution zoom in the editor, undo and redo, foreground brightness, share, live view while stacking, sharpness chart, frame thumbnails, automatic base frame, and "Stack again" after changing which frames to keep.
- Time slider and lens-matched camera overlay in the sky map.
- Tests for the C++ engine, and a GitHub Actions build.

### Removed
- The Vulkan path. At 42 MP it copied about 2.9 GB to and from GPU buffers for every frame, and allocated them anew each time, to speed up a step that now takes about 0.2 s on two CPU cores. Decoding is what takes the time.

### Upgrading
- Finished stacks open as before, and are re-tuned the first time you open them in the editor.
- A stack paused in 1.1 starts again from the beginning.

---

## [1.1.0] - 2026-12-18
### Performance & Hardware Acceleration (Snapdragon 8 Gen 3 / Adreno 750)
- **Adreno 750 Vulkan Compute GPU Backend:** Added compiled SPIR-V compute shaders (`warp_accum_pass1.comp`, `warp_accum_pass2.comp`) for GPU-accelerated projective homography warping, bilinear sampling, and 2-pass sigma-clipping on unified LPDDR5X memory, with automatic CPU fallback.
- **6-Core ARM64 NEON Thread Pool:** Added a persistent C++17 `ParallelPool` compiled with `-march=armv8.2-a+fp16+dotprod` across RAW float conversion, sky mask feathering, Freeze Ground accumulation, Richardson-Lucy star deconvolution, light pollution removal, Asinh nebula stretch, and 16-bit TIFF export.
- **Zero-Copy File Descriptor (`mmap`) RAW Decoding:** Eliminated JVM `ByteArray` heap copies by mapping Android `ParcelFileDescriptor`s directly into LibRaw, plus switched full-res demosaicing to faster PPG (`user_qual = 2`).
- **Single-Pass Pass 1 Pipeline:** Combined frame quality scoring, star alignment, and accumulation into a single native decode pass (eliminating double-decoding).
- **In-RAM Accumulators with Periodic Checkpoints:** Keeps active stacking buffers in RAM and flushes checkpoints to disk every 8 frames (and immediately on Pause, Thermal Pause, or Completion), cutting flash I/O by ~90%.
- **Live Hardware Telemetry:** Displays the active compute backend (e.g., `Vulkan GPU (Adreno 750) + 6-Core NEON`) in the background stacking banner and notification.

### Camera & Format Compatibility
- Upgraded **LibRaw** to **0.22.3** (thread-safe `-pthread` build).
- Added support for **Nikon Z f** (Lossless Compressed / Uncompressed `.NEF`), latest **Canon `.CR3`** bodies (EOS R5 Mark II, R6 Mark II, R8, R50, etc.), **Sony `.HIF` / `.HEIF`**, and extended RAW extensions (`.NRW`, `.PEF`, `.SRW`, `.RWL`, `.SRF`, `.SR2`).

### Build Improvements
- Automatically redirects Gradle build intermediates outside Windows OneDrive folders (`%LOCALAPPDATA%\DarkSkyStackerBuild`) to prevent file-locking errors on native `.so` libraries.

---

## [1.0.0] - 2026-12-17
### Initial Release
- Native C++17 + LibRaw streaming astrophotography stacking engine supporting 42 MP Sony `.ARW` stacks in **Fast 10 MP (2×2 Bin)** and **Full Resolution** modes.
- **Stacking Modes:** Milky Way + Landscape (*Freeze Ground*), Sky Only / Deep Sky, and Star Trails, with optional Dark Frame calibration and 2-pass Sigma-Clipping (plane/satellite rejection).
- **Background Execution & Pause/Resume:** Foreground Service with live notifications, `PARTIAL_WAKE_LOCK`, thermal cooldown pacing, and crash/reboot-safe checkpoints.
- **Auto-Discard Bad Frames:** Per-frame star count, FWHM blur, trailing eccentricity, and cloud/sky brightness scoring with presets, manual dials, and per-frame overrides.
- **S-Pen / Touch Sky Mask Painter** for Freeze Ground horizon masking.
- **Dark Sky Editing Suite:** Auto-calibration + 22 manual astro dials (Asinh Nebula Stretch, Light Pollution Removal, Nebula Haze Lift, PSF Star/Trail Richardson-Lucy Deconvolution, Star Reduction, SCNR Green-Cast Kill, Chroma/Luma Denoise), live RGB histogram, Before/After compare, and **16-bit TIFF** / **JPEG** export.
- **Stellarium-Style Live Sky Map:** AR Camera Overlay + Interactive Star Chart with Southern & Northern constellations, bright stars, nebulae/galaxies, live Sun/Moon/Planet ephemeris, animated Figure-8 Compass Calibration assistant, and Red Night-Vision mode.
