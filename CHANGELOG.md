# Changelog

All notable changes to **DarkSky Stacker** are documented in this file.

## [1.4.0] - 2026-12-24

Measured on a 2-core x86 machine. Not yet run on a phone.

### Added
- **Optional AI for stars and noise.** Two switches, off by default. A small neural network (1.1 MB, part of the app) runs in the engine on the phone, without internet or extra libraries. With both off, pictures come out exactly as before.
  - On eight simulated skies it had not been trained on, seven kept their nebulae better than with the usual method. The error of the sky without stars fell to about a third (geometric mean). The eighth was a draw. These skies come from the same simulator as the training pictures.
  - On a separately made crowded field of 70,000 stars the usual method stays ahead: 1.7% error against 2.2%.
  - A 42 MP export takes 71 s with AI and 6 s without. The preview takes about 2 s when a switch is turned on.
- The training code, in `ml/`.

### Changed
- Applying a look leaves the AI switches as they are.

---

## [1.3.0] - 2026-12-24

Measured on synthetic pictures with a known right answer, on a 2-core x86 machine. Not yet run on a phone.

### Added
- **Stars, separate from the sky.** Hide faint stars, shrink them, remove halos, take them out, round off trailed ones, restore colour, remove fringes, add glow and spikes. In a crowded test field of 70,000 stars the rebuilt sky was within 1.8% (rms) of the true one.
- Automatic settings now thin out crowded fields to about 4000 stars.
- Generalised hyperbolic stretch, white point, shadows, highlights, vignette, and tone curves.
- White balance from the stars or a tapped grey point, vibrance, colour mixer, colour grading.
- Structure, dust lanes, core recovery, red nebulae, fine detail, dark corner correction, stripe and hot pixel removal.
- Erase satellites, planes and spots with a finger.
- Crop, straighten, turn, mirror.
- Contrast, warmth, saturation, texture and noise removal for the foreground alone.
- Ten looks, and saving your own.
- PNG and FITS export, sizes for sharing, and starless or stars-only files for layering in other programs.
- Sharing with any app, saving to any folder, and Google Drive and Google Photos, through their apps or directly ([setup](docs/google-setup.md)).
- Flat frames.

### Changed
- Noise removal uses wavelets on the starless sky. At full strength it cut colour noise by 82% and grain error by 44% in the test field, and left the brightness of stars unchanged.
- Sky detail tools no longer touch stars.
- LibRaw updated from 0.22.3 to the development version of 21 December 2026, which adds newer Sony and Nikon formats.

### Fixed
- A dashed dark line along the horizon in previews and small exports.
- RAW files that were cut short were stacked with the missing part black. They are now left out.

### Security
- Closed four published memory-safety faults in LibRaw 0.22.3 (CVE-2026-135167, CVE-2026-135177, CVE-2026-150694, CVE-2026-150718).
- Damaged project files and settings can no longer crash the editor.
- Projects are left out of cloud backups; Gradle and GitHub Actions are pinned. See [SECURITY.md](SECURITY.md).

### Upgrading
- Saved edits open with the same settings. Noise and star dials work better than before, so pictures can look slightly different.

---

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
