# DarkSky Stacker (Android)

Stacks night-sky photos on the phone: it aligns the stars, averages the noise away, removes satellites, keeps the foreground still, and edits and exports the result at full size. It also shows when the Milky Way core is up and where to point the camera.

## What it does

- Stacks RAW files from Sony, Nikon, Canon, Fujifilm, Olympus, Panasonic, Pentax and DNG, plus JPEG and HEIF, at quarter size (2×2 binning) or full size.
- Three modes: Milky Way with a landscape, sky only, and star trails.
- Finds the horizon by itself. You can check it or paint over it.
- Scores every frame for star size, trailing, star count and cloud, and leaves out the bad ones. You can overrule any of them and stack again.
- Removes satellites and planes from sequences of four frames or more.
- Subtracts dark frames.
- Runs in the background with pause and resume. Progress is saved about once a minute, and a stack killed halfway continues from there.
- Editor with live preview, 1:1 zoom, undo, before/after, and export to full-size JPEG or 16-bit TIFF.
- Tonight: dark hours, Moon, and the window for the galactic core, for the next 14 nights. Includes an NPF exposure calculator.
- Sky map that follows the phone, over the camera if you like, corrected to true north.
- Red night vision for the whole app.

## Building

Android Studio, or JDK 21 or newer with Android SDK 35, NDK `27.3.13750724` and CMake `3.31.6`.

```powershell
.\gradlew.bat :app:testDebugUnitTest :app:assembleRelease
```

Use the release build on the phone. Compose runs noticeably slower in debug builds. The release build is signed with the debug key so that it installs directly; replace that before publishing.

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
