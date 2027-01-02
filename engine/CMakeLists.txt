cmake_minimum_required(VERSION 3.25)
project(picanative LANGUAGES CXX)
# symbols beside the optimized binaries (.pdb): profilers and crash reports name the functions
if (MSVC)
  add_compile_options(/Zi)
  add_link_options(/DEBUG /OPT:REF /OPT:ICF)
endif ()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON) # the static parts go into the shared library

# Engine core: pure modules, no graphics API.
add_library(picanative STATIC
  src/color.cpp
  src/geometry.cpp
  src/pica.cpp
  src/shadergen_vertex.cpp
  src/shadergen_files.cpp
  src/texture.cpp
  src/transfer.cpp
  src/vertex.cpp
)
target_include_directories(picanative PUBLIC include)
# what translations made ahead are checked against: the translator's own source, the same from one build to the next
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/shadergen_vertex.cpp" PICANATIVE_TRANSLATOR)
string(SUBSTRING "${PICANATIVE_TRANSLATOR}" 0 16 PICANATIVE_TRANSLATOR)
set_source_files_properties(src/shadergen_vertex.cpp PROPERTIES COMPILE_DEFINITIONS "PICANATIVE_TRANSLATOR=\"own-${PICANATIVE_TRANSLATOR}\"")
# and the pipelines a game made in its earlier runs: against all that writes their shaders. For src/draw.cpp a number set
# by hand, so that additions there leave them valid: CHANGE IT with any change to the key (draw::Config) or the vertex
# stage of draws that were possible before (the fragment stage is written anew from the key: Renderer::read_recipe)
set(PICANATIVE_RECIPES "9f50bcb94879aeae8046082eeae57564ed782edcf216a866a05670a65c377895")
string(SHA256 PICANATIVE_RECIPES "${PICANATIVE_RECIPES}${PICANATIVE_TRANSLATOR}")
string(SUBSTRING "${PICANATIVE_RECIPES}" 0 16 PICANATIVE_RECIPES)
set_source_files_properties(src/upkeep.cpp PROPERTIES COMPILE_DEFINITIONS "PICANATIVE_RECIPES=\"${PICANATIVE_RECIPES}\"")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/shadergen_vertex.cpp)
if (MSVC)
  target_compile_options(picanative PRIVATE /W4 /permissive-)
else ()
  target_compile_options(picanative PRIVATE -Wall -Wextra)
endif ()

# GPU layer: Dawn (WebGPU), found as Aurora ships it (a prebuilt install tree,
# https://github.com/encounter/dawn-build), through CMAKE_PREFIX_PATH or Dawn_DIR.
if (ANDROID)
  # Dawn as Aurora ships it for Android: a static library (its CMake config
  # names a liblog path on the machine that built it, so the target is ours)
  set(PICANATIVE_DAWN_ANDROID "" CACHE PATH "Dawn prebuilt for Android (include/, lib/libwebgpu_dawn.a)")
  add_library(dawn::webgpu_dawn STATIC IMPORTED)
  set_target_properties(dawn::webgpu_dawn PROPERTIES
    IMPORTED_LOCATION "${PICANATIVE_DAWN_ANDROID}/lib/libwebgpu_dawn.a"
    INTERFACE_INCLUDE_DIRECTORIES "${PICANATIVE_DAWN_ANDROID}/include"
    INTERFACE_LINK_LIBRARIES "log;android;dl")
else ()
  find_package(Threads REQUIRED) # what its targets name
  find_package(Dawn CONFIG REQUIRED)
endif ()
add_library(picanative_gpu STATIC src/gpu.cpp src/commands.cpp src/workers.cpp src/draw.cpp src/renderer.cpp src/between.cpp src/upkeep.cpp src/late.cpp src/shapes.cpp src/vertex_batch.cpp src/sampler.cpp)
set_source_files_properties(src/vertex_batch.cpp PROPERTIES COMPILE_OPTIONS "-O3;-ffp-contract=off;-Wno-psabi")
set_source_files_properties(src/workers.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti") # as Dawn is
target_include_directories(picanative_gpu PUBLIC include)
target_link_libraries(picanative_gpu PUBLIC picanative dawn::webgpu_dawn)

# the engine as a shared library with a C interface (include/picanative/api.h)
add_library(picanative_api SHARED src/api.cpp src/display.cpp)
target_link_libraries(picanative_api PRIVATE picanative_gpu)
target_include_directories(picanative_api PUBLIC include)
set_target_properties(picanative_api PROPERTIES OUTPUT_NAME picanative_engine)
if (UNIX AND NOT APPLE)
  # the C interface and the translator (for a tool beside it): the rest of Dawn's and the C++ library's names stay inside
  target_link_options(picanative_api PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/engine.map" -Wl,--gc-sections
    -Wl,--wrap=pthread_create) # src/gpu.cpp: Dawn's threads at a low priority
  set_property(TARGET picanative_api APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/engine.map")
endif ()

# the window (src/window.cpp), with SDL3 as Aurora ships it: through
# CMAKE_PREFIX_PATH or SDL3_DIR
set(PICANATIVE_SDL3_SOURCE "" CACHE PATH "SDL3's sources, to build it with the engine (Android)")
set(PICANATIVE_SDL3_LIBRARY "" CACHE FILEPATH "or an SDL3 already built (libSDL3.so), with its headers' folder:")
set(PICANATIVE_SDL3_INCLUDE "" CACHE PATH "SDL3's headers, beside PICANATIVE_SDL3_LIBRARY")
if (PICANATIVE_SDL3_LIBRARY)
  add_library(SDL3::SDL3 SHARED IMPORTED)
  set_target_properties(SDL3::SDL3 PROPERTIES
    IMPORTED_LOCATION "${PICANATIVE_SDL3_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${PICANATIVE_SDL3_INCLUDE}")
  set(SDL3_FOUND TRUE)
elseif (PICANATIVE_SDL3_SOURCE)
  set(SDL_SHARED ON CACHE BOOL "" FORCE)
  set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  add_subdirectory("${PICANATIVE_SDL3_SOURCE}" SDL3 EXCLUDE_FROM_ALL)
  set(SDL3_FOUND TRUE)
else ()
  find_package(SDL3 CONFIG)
endif ()
if (SDL3_FOUND)
  target_sources(picanative_api PRIVATE src/window.cpp src/pads.cpp)
  target_link_libraries(picanative_api PRIVATE SDL3::SDL3)
endif ()
