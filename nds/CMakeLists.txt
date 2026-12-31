# The Nintendo DS side: a converter (dsrecomp) and the engine that runs what it makes (dsrun plays without a window).
cmake_minimum_required(VERSION 3.20)
project(trinuki-nds CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CORE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/arm-recomp-core)
set(BIOS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/freebios)

# the system's own calls, from FreeBIOS
set(bios_text "#pragma once\n#include <cstdint>\n")
foreach(cpu arm9 arm7)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BIOS}/drastic_bios_${cpu}.bin)
  file(READ ${BIOS}/drastic_bios_${cpu}.bin bytes HEX)
  string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
  string(APPEND bios_text "constexpr uint8_t bios_${cpu}[] = {${bytes}};\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/bios.h CONTENT "${bios_text}" @ONLY)

add_library(arm STATIC ${CORE}/common/arm_decode.cpp ${CORE}/common/thumb_decode.cpp ${CORE}/common/arm_ir.cpp
  ${CORE}/common/interpreter.cpp ${CORE}/profiles/armv5te_nds/arm_codegen.cpp)
target_include_directories(arm SYSTEM PUBLIC ${CORE}/common ${CORE}/profiles/armv5te_nds ${CORE}/include)

# the DSi's sound processor, from Teakra
set(TEAKRA ${CMAKE_CURRENT_SOURCE_DIR}/third_party/teakra)
add_library(teakra STATIC ${TEAKRA}/src/ahbm.cpp ${TEAKRA}/src/apbp.cpp ${TEAKRA}/src/btdmp.cpp ${TEAKRA}/src/dma.cpp ${TEAKRA}/src/memory_interface.cpp
  ${TEAKRA}/src/mmio.cpp ${TEAKRA}/src/processor.cpp ${TEAKRA}/src/teakra.cpp ${TEAKRA}/src/timer.cpp)
target_include_directories(teakra SYSTEM PUBLIC ${TEAKRA}/include PRIVATE ${TEAKRA}/src ${TEAKRA}/include/teakra/impl)

add_library(nds STATIC src/rom.cpp src/code.cpp src/memory.cpp src/cpu.cpp src/system.cpp src/devices.cpp src/camera.cpp src/card.cpp src/dsi.cpp src/dsp.cpp src/nand.cpp src/solid.cpp src/sound.cpp src/video.cpp)
target_include_directories(nds PUBLIC include src PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(nds PUBLIC arm teakra)
target_compile_options(nds PRIVATE -Wall -Wextra)

find_package(Threads REQUIRED)
add_executable(dsrecomp src/convert.cpp src/recomp_main.cpp)
target_compile_definitions(dsrecomp PRIVATE DS_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/include" DS_CORE_INCLUDE="${CORE}/common")
target_link_libraries(dsrecomp nds Threads::Threads)

add_executable(dsrun src/run_main.cpp)
target_link_libraries(dsrun nds ${CMAKE_DL_LIBS})
set_target_properties(dsrun PROPERTIES ENABLE_EXPORTS ON)

if(ANDROID)  # what the app opens a game with
  add_library(trinuki_ds SHARED android/player.cpp src/gpu.cpp)
  target_link_libraries(trinuki_ds nds log android EGL GLESv3)
endif()
