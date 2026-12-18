# Changelog

All notable changes to **DarkSky Stacker** are documented in this file.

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
