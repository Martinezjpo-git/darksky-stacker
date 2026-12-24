# Security

## What the app holds and where it goes

- Photos are read through Android's file picker, with access only to what was picked. Projects and stacks stay in the app's private storage, and are left out of cloud backups.
- The network is used for one thing: uploading a finished export to Google Drive or Photos when you ask for it. The AI options run on the phone and use no connection. There are no analytics, ads or accounts of our own. Unencrypted connections are switched off.
- Location and camera are used on the phone only, for the sky map and the Tonight page, and only if allowed.
- Sharing lends the receiving app one file. No other app can start the stacking service or read projects.

## RAW files are the main risk

A RAW file is complicated, and a deliberately damaged one can attack the program that reads it. The app reads them with [LibRaw](https://www.libraw.org/).

The bundled copy is LibRaw's development version at commit `2dba476` (21 December 2026), not the 0.22.3 release. That release has published memory-safety faults, and no fixed release is out yet. The bundled commit contains the fixes for:

- CVE-2026-135167 (Sony lossless JPEG)
- CVE-2026-135177 (Pentax four-shot files)
- CVE-2026-150694 and CVE-2026-150718 (Canon CR3)

CVE-2026-135176 (Fujifilm X-Trans) is still open in that commit. It needs LibRaw's own noise threshold or chromatic aberration correction to be switched on. The app uses neither, and `raw_decoder.cpp` must stay that way until it is fixed.

Move to the next stable release when there is one:

1. Replace `app/src/main/cpp/third_party/LibRaw` with the new source.
2. Compare the file list in `app/src/main/cpp/CMakeLists.txt` with LibRaw's `Makefile.devel`.
3. Run the engine tests.

Only stack RAW files you or someone you trust took.

## Checks

The engine tests cover damaged and oversized project files, out-of-range settings, and RAW files that are cut short. Before 1.3.0 the native code was also run under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer, and all its file readers were fuzzed with damaged copies of valid files. The RAW samples for that were uncompressed DNG files, so LibRaw's decoders for compressed ARW, NEF and CR3 were not covered by it.

For 1.4.0 the engine tests were run under the same sanitizers again, and fuzzing was repeated with damaged copies of the network file added. The app refuses a network file that is cut short, too long or of another shape.

Build downloads are pinned: Gradle by checksum, GitHub Actions by commit.
