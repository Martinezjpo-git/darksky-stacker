cmake_minimum_required(VERSION 3.22.1)
project(darksky_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- LibRaw 0.22.3 Static Library (Thread-Safe, supports Sony ARW, Nikon Zf NEF, Canon CR3, DNG, Fuji, Olympus, etc.) ---
set(LIBRAW_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/LibRaw")

set(LIBRAW_SOURCES
    ${LIBRAW_DIR}/src/libraw_c_api.cpp
    ${LIBRAW_DIR}/src/libraw_datastream.cpp
    ${LIBRAW_DIR}/src/decoders/canon_600.cpp
    ${LIBRAW_DIR}/src/decoders/crx.cpp
    ${LIBRAW_DIR}/src/decoders/pana8.cpp
    ${LIBRAW_DIR}/src/decoders/decoders_dcraw.cpp
    ${LIBRAW_DIR}/src/decoders/sonycc.cpp
    ${LIBRAW_DIR}/src/decompressors/losslessjpeg.cpp
    ${LIBRAW_DIR}/src/decoders/decoders_libraw_dcrdefs.cpp
    ${LIBRAW_DIR}/src/decoders/olympus14.cpp
    ${LIBRAW_DIR}/src/decoders/decoders_libraw.cpp
    ${LIBRAW_DIR}/src/decoders/dng.cpp
    ${LIBRAW_DIR}/src/decoders/fp_dng.cpp
    ${LIBRAW_DIR}/src/decoders/fuji_compressed.cpp
    ${LIBRAW_DIR}/src/decoders/generic.cpp
    ${LIBRAW_DIR}/src/decoders/kodak_decoders.cpp
    ${LIBRAW_DIR}/src/decoders/load_mfbacks.cpp
    ${LIBRAW_DIR}/src/decoders/smal.cpp
    ${LIBRAW_DIR}/src/decoders/unpack_thumb.cpp
    ${LIBRAW_DIR}/src/decoders/unpack.cpp
    ${LIBRAW_DIR}/src/demosaic/aahd_demosaic.cpp
    ${LIBRAW_DIR}/src/demosaic/ahd_demosaic.cpp
    ${LIBRAW_DIR}/src/demosaic/dcb_demosaic.cpp
    ${LIBRAW_DIR}/src/demosaic/dht_demosaic.cpp
    ${LIBRAW_DIR}/src/demosaic/misc_demosaic.cpp
    ${LIBRAW_DIR}/src/demosaic/xtrans_demosaic.cpp
    ${LIBRAW_DIR}/src/integration/dngsdk_glue.cpp
    ${LIBRAW_DIR}/src/integration/rawspeed_glue.cpp
    ${LIBRAW_DIR}/src/metadata/adobepano.cpp
    ${LIBRAW_DIR}/src/metadata/canon.cpp
    ${LIBRAW_DIR}/src/metadata/ciff.cpp
    ${LIBRAW_DIR}/src/metadata/cr3_parser.cpp
    ${LIBRAW_DIR}/src/metadata/epson.cpp
    ${LIBRAW_DIR}/src/metadata/exif_gps.cpp
    ${LIBRAW_DIR}/src/metadata/fuji.cpp
    ${LIBRAW_DIR}/src/metadata/identify_tools.cpp
    ${LIBRAW_DIR}/src/metadata/identify.cpp
    ${LIBRAW_DIR}/src/metadata/kodak.cpp
    ${LIBRAW_DIR}/src/metadata/leica.cpp
    ${LIBRAW_DIR}/src/metadata/makernotes.cpp
    ${LIBRAW_DIR}/src/metadata/mediumformat.cpp
    ${LIBRAW_DIR}/src/metadata/minolta.cpp
    ${LIBRAW_DIR}/src/metadata/misc_parsers.cpp
    ${LIBRAW_DIR}/src/metadata/nikon.cpp
    ${LIBRAW_DIR}/src/metadata/normalize_model.cpp
    ${LIBRAW_DIR}/src/metadata/olympus.cpp
    ${LIBRAW_DIR}/src/metadata/hasselblad_model.cpp
    ${LIBRAW_DIR}/src/metadata/p1.cpp
    ${LIBRAW_DIR}/src/metadata/pentax.cpp
    ${LIBRAW_DIR}/src/metadata/samsung.cpp
    ${LIBRAW_DIR}/src/metadata/sony.cpp
    ${LIBRAW_DIR}/src/metadata/tiff.cpp
    ${LIBRAW_DIR}/src/postprocessing/aspect_ratio.cpp
    ${LIBRAW_DIR}/src/postprocessing/dcraw_process.cpp
    ${LIBRAW_DIR}/src/postprocessing/mem_image.cpp
    ${LIBRAW_DIR}/src/postprocessing/postprocessing_aux.cpp
    ${LIBRAW_DIR}/src/postprocessing/postprocessing_utils_dcrdefs.cpp
    ${LIBRAW_DIR}/src/postprocessing/postprocessing_utils.cpp
    ${LIBRAW_DIR}/src/preprocessing/ext_preprocess.cpp
    ${LIBRAW_DIR}/src/preprocessing/raw2image.cpp
    ${LIBRAW_DIR}/src/preprocessing/subtract_black.cpp
    ${LIBRAW_DIR}/src/tables/cameralist.cpp
    ${LIBRAW_DIR}/src/tables/colorconst.cpp
    ${LIBRAW_DIR}/src/tables/colordata.cpp
    ${LIBRAW_DIR}/src/tables/wblists.cpp
    ${LIBRAW_DIR}/src/utils/curves.cpp
    ${LIBRAW_DIR}/src/utils/decoder_info.cpp
    ${LIBRAW_DIR}/src/utils/init_close_utils.cpp
    ${LIBRAW_DIR}/src/utils/open.cpp
    ${LIBRAW_DIR}/src/utils/phaseone_processing.cpp
    ${LIBRAW_DIR}/src/utils/read_utils.cpp
    ${LIBRAW_DIR}/src/utils/thumb_utils.cpp
    ${LIBRAW_DIR}/src/utils/utils_dcraw.cpp
    ${LIBRAW_DIR}/src/utils/utils_libraw.cpp
    ${LIBRAW_DIR}/src/write/apply_profile.cpp
    ${LIBRAW_DIR}/src/write/file_write.cpp
    ${LIBRAW_DIR}/src/write/tiff_writer.cpp
    ${LIBRAW_DIR}/src/x3f/x3f_parse_process.cpp
    ${LIBRAW_DIR}/src/x3f/x3f_utils_patched.cpp
)

add_library(libraw_static STATIC ${LIBRAW_SOURCES})
target_include_directories(libraw_static PUBLIC ${LIBRAW_DIR})
# Thread-safe LibRaw build (-pthread, no LIBRAW_NOTHREADS) for pipelined concurrent RAW decoding
target_compile_options(libraw_static PRIVATE -O3 -pthread -w)

# --- DarkSky Native Engine (Multi-Core ARM64 NEON + Adreno 750 Vulkan Compute) ---
add_library(darksky_engine SHARED
    raw_decoder.cpp
    star_align.cpp
    stack_accumulator.cpp
    vulkan_compute.cpp
    astro_editor.cpp
    jni_bridge.cpp
)

target_include_directories(darksky_engine PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

set(ENGINE_FLAGS -O3 -ffast-math -funroll-loops -pthread -Wall -Wextra -Wno-unused-parameter)
if(ANDROID_ABI STREQUAL "arm64-v8a")
    # Snapdragon 8 Gen 3 (ARMv9 / Cortex-X4 + A720): enable NEON + FP16 + dotprod vectorization
    list(APPEND ENGINE_FLAGS -march=armv8.2-a+fp16+dotprod)
endif()
target_compile_options(darksky_engine PRIVATE ${ENGINE_FLAGS})

find_library(log-lib log)
find_library(jnigraphics-lib jnigraphics)
find_library(vulkan-lib vulkan)

target_link_libraries(darksky_engine
    libraw_static
    ${log-lib}
    ${jnigraphics-lib}
    ${vulkan-lib}
    z
    m
)
