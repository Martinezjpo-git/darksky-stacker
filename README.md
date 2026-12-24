# DarkSky Stacker (Android)

Stacks night-sky photos on the phone: it aligns the stars, averages the noise away, removes satellites, keeps the foreground still, and edits and exports the result at full size. It also shows when the Milky Way core is up and where to point the camera.

## What it does

- Stacks RAW files from Sony, Nikon, Canon, Fujifilm, Olympus, Panasonic, Pentax and DNG, plus JPEG and HEIF, at quarter size (2×2 binning) or full size.
- Three modes: Milky Way with a landscape, sky only, and star trails.
- Finds the horizon by itself. You can check it or paint over it.
- Scores every frame for star size, trailing, star count and cloud, and leaves out the bad ones. You can overrule any of them and stack again.
- Removes satellites and planes from sequences of four frames or more.
- Subtracts dark frames and corrects dark corners and dust with flat frames.
- Runs in the background with pause and resume. Progress is saved about once a minute, and a stack killed halfway continues from there.
- Editor with live preview, 1:1 zoom, undo and before/after. See below.
- Exports JPEG, PNG, 16-bit TIFF and 32-bit FITS, whole or resized, with or without stars.
- Saves to the phone, shares with any app, or uploads to Google Drive and Google Photos.
- Tonight: dark hours, Moon, and the window for the galactic core, for the next 14 nights. Includes an NPF exposure calculator.
- Sky map that follows the phone, over the camera if you like, corrected to true north.
- Red night vision for the whole app.

## The editor

The app lists the stars it can detect in the finished stack and lifts them off the sky. Stars and sky can then be edited apart.

- **Stars:** hide the faint ones, make them smaller, remove their glow, take them out entirely, round off trailed ones, bring colour back into burnt-out ones, remove purple fringes, add glow or diffraction spikes.
- **Light:** arcsinh or generalised hyperbolic stretch, exposure, black and white point, shadows, highlights, midtones, contrast, vignette.
- **Curves:** overall and per channel.
- **Colour:** white balance from the stars or a grey point, temperature, tint, saturation, vibrance, green cast removal, a six-colour mixer, shadow and highlight tints.
- **Sky:** light pollution removal, Milky Way lift, structure, dust lanes, core recovery, red nebulae, fine detail.
- **Noise:** wavelet colour noise and grain removal, stripes, hot pixels.
- **Ground:** its own brightness, contrast, warmth, saturation, texture and noise removal.
- **Repair:** erase satellites, planes and spots with a finger; even out dark corners.
- **Crop:** fixed shapes, straighten, turn, mirror.
- **Looks:** ten starting points, plus your own.

### Optional AI

Star removal and noise removal use classical image processing. It works well on point-like stars, but thin bright filaments in nebulae can be mistaken for rows of stars and lose detail.

Two switches, both off by default, hand those steps to a small neural network instead: **Find stars with AI** under Stars and **Use AI for the sky** under Noise. The rest of the editor works the same either way.

- It runs on the phone, inside the app's own engine. It needs no internet, and no picture leaves the phone.
- It keeps far more structure in nebulae. In plain, crowded star fields the usual method is cleaner. Try both.
- It is slow and needs about 450 MB more memory. On a 2-core x86 computer a full 42 MP export took 71 s with AI and 6 s without. It has not been timed on a phone.
- It was trained on simulated skies only, for about two hours. [ml/README.md](ml/README.md) explains how to train a better one.

## Building

Android Studio, or JDK 21 or newer with Android SDK 35, NDK `27.3.13750724` and CMake `3.31.6`.

```powershell
.\gradlew.bat :app:testDebugUnitTest :app:assembleRelease
```

Use the release build on the phone. Compose runs noticeably slower in debug builds. The release build is signed with the debug key so that it installs directly; replace that before publishing.

To upload straight to Google Drive or Photos, register your build once: [docs/google-setup.md](docs/google-setup.md).

`gradle.properties` points at Android Studio's JDK on Windows. On another system add `-Dorg.gradle.java.home=$JAVA_HOME`.

### Engine tests

The C++ engine has its own tests, which run on a computer without the Android SDK:

```sh
cmake -S engine-tests -B build/engine-tests && cmake --build build/engine-tests && ctest --test-dir build/engine-tests --output-on-failure
```

GitHub Actions runs both sets and builds the APK on every push (`.github/workflows/build.yml`).

## How a stack is made

1. A few frames around the middle are scored and the best becomes the base frame. Its white balance is used for all frames.
2. Frames are decoded several at a time (`raw_decoder.cpp`) and handed over in order.
3. Stars are measured at full resolution and matched to the base frame (`star_align.cpp`).
4. Pass 1 keeps a count, sum and sum of squares per pixel (`stack_accumulator.cpp`).
5. Pass 2 reads the frames again and drops samples that disagree with the other frames at the same pixel.
6. The result is a linear float image. The editor maps it from disk and renders only what is needed (`astro_editor.cpp`).

## How the editor works

Settings are listed once in `edit_params.def` for C++ and in `EditKey` for Kotlin; a unit test keeps the two in step. Order of work, all but the last three steps in linear light:

1. Hot pixels, dark corners, stripes.
2. Light pollution, star sharpening, neutral background.
3. `star_catalog.cpp` lists the stars; `editor_stars.cpp` lifts them off and fills the sky behind them.
4. `editor_detail.cpp` removes noise from the starless sky.
   With AI on, `sky_net.cpp` runs the network once for both of these steps.
5. Sky and stars are stretched separately, and the stars changed as asked.
6. Sky detail, then both are put back together.
7. Contrast, colour, curves (`editor_finish.cpp`).
8. Crop, turn and resize while writing the file (`editor_export.cpp`).

See [SECURITY.md](SECURITY.md) for how files and accounts are handled.
