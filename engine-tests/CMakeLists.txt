# Runs the C++ engine's tests on a computer, no phone or Android SDK needed:
#   cmake -S engine-tests -B build/engine-tests -DCMAKE_BUILD_TYPE=Release && cmake --build build/engine-tests && ctest --test-dir build/engine-tests --output-on-failure
cmake_minimum_required(VERSION 3.22)
project(darksky_engine_tests C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
find_package(Threads REQUIRED)

set(ENGINE ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/cpp)
file(GLOB_RECURSE LIBRAW_SOURCES ${ENGINE}/third_party/LibRaw/src/*.cpp)
# The app's CMakeLists.txt lists the files that belong in the build; "_ph" files are alternatives to them.
list(FILTER LIBRAW_SOURCES EXCLUDE REGEX "_ph\\.cpp$")

add_library(raw STATIC ${LIBRAW_SOURCES})
target_include_directories(raw PUBLIC ${ENGINE}/third_party/LibRaw)
target_compile_options(raw PRIVATE -w)
target_link_libraries(raw PUBLIC Threads::Threads)

add_executable(engine_tests
    engine_tests.cpp
    ${ENGINE}/astro_editor.cpp
    ${ENGINE}/block_pool.cpp
    ${ENGINE}/editor_detail.cpp
    ${ENGINE}/editor_export.cpp
    ${ENGINE}/editor_finish.cpp
    ${ENGINE}/editor_stars.cpp
    ${ENGINE}/raw_decoder.cpp
    ${ENGINE}/sky_net.cpp
    ${ENGINE}/stack_accumulator.cpp
    ${ENGINE}/star_align.cpp
    ${ENGINE}/star_catalog.cpp
)
target_include_directories(engine_tests PRIVATE ${ENGINE})
target_compile_options(engine_tests PRIVATE -ffast-math -Wall -Wextra)
target_compile_definitions(engine_tests PRIVATE SKY_NET_FILE="${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/sky_net.bin")
target_link_libraries(engine_tests PRIVATE raw)

enable_testing()
add_test(NAME engine COMMAND engine_tests)
