# DarkSky Stacker (Android)

An easy-to-use, Sequator-inspired astrophotography stacking & sky-finding app for Android, engineered for high-resolution RAW stacks (e.g., hundreds of 42 MP Sony A7R II `.ARW` files) on devices like the Galaxy S24 Ultra.

## Features
- **Native C++17 + LibRaw Streaming Engine:** Decodes Sony `.ARW` (plus `.DNG`, `.CR2`, `.NEF`, JPEG) one frame at a time with flat RAM usage. Supports **Fast 10 MP (2×2 Bin)** and **Full 42 MP**.
- **Flexible Stacking Modes:** *Milky Way + Landscape (Freeze Ground)*, *Sky Only / Deep Sky*, and *Star Trails*, plus optional **Dark Frames** and **2-Pass Sigma-Clipping** (plane/satellite removal).
- **Background Execution & Pause/Resume Checkpoints:** Runs in a Foreground Service with live notifications, WakeLock, thermal cooldown pacing, and per-frame disk checkpoints.
- **Auto-Discard Bad Frames:** Scores star sharpness (FWHM), trailing (eccentricity), star count, and clouds/sky brightness per frame, with full manual dials and per-frame overrides.
- **S-Pen / Touch Sky Mask Painter:** Brightened `.ARW` preview for painting sky vs. frozen foreground.
- **Dark Sky Editing Suite:** Auto-calibration + 22 manual dials (Asinh Nebula Stretch, Light Pollution Removal, Nebula Haze Lift, PSF Star/Trail Richardson-Lucy Deconvolution, Star Reduction, SCNR Green-Cast Kill, Chroma/Luma Denoise), live RGB histogram, Before/After compare, and **16-bit TIFF** / **JPEG** export.
- **Stellarium-Style Live Sky Map & Compass Calibration:** AR Camera Overlay + Interactive Star Chart (Southern & Northern constellations, bright stars, nebulae/galaxies, live Sun/Moon/Planet ephemeris), animated Figure-8 compass calibration guide, and Red Night-Vision mode.

## Building
Requires Android Studio (or JDK 25), Android SDK (API 35), NDK `27.3.13750724`, and CMake `3.31.6`.
```powershell
.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug
```
