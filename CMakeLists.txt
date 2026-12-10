# AlienModUI.dll + AlienInjectorUI.exe + AlienModSetup.exe (x86). Исходники мода лежат в корне папки. Сборка — devuild.bat.
#   Visual Studio:  cmake -S . -B build -A Win32 && cmake --build build --config Release
#   MSYS2 MINGW32:  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
cmake_minimum_required(VERSION 3.20)
project(AlienModStandalone LANGUAGES C CXX RC)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "AI.exe 32-битный: собирай x86 (Visual Studio: -A Win32; MSYS2: mingw32)")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(ALIENMOD_BINARY_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH "Directory for built player binaries")
foreach(cfg "" _DEBUG _RELEASE _RELWITHDEBINFO _MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY${cfg} ${ALIENMOD_BINARY_DIR})
endforeach()

file(GLOB MOD_SRC ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
set(IMGUI libs/imgui)
set_property(SOURCE mp_concept_portraits.rc PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/data/UI/DLC/MP_CONCEPT_ALIEN.DDS"
  "${CMAKE_CURRENT_SOURCE_DIR}/data/UI/DLC/MP_CONCEPT_TAYLOR.DDS"
  "${CMAKE_CURRENT_SOURCE_DIR}/data/UI/DLC/MP_CONCEPT_SAMUELS.DDS"
  "${CMAKE_CURRENT_SOURCE_DIR}/data/UI/DLC/MP_CONCEPT_WORKING_JOE.DDS")
add_library(AlienMod SHARED ${MOD_SRC} standalone/standalone.cpp mp_concept_portraits.rc
  ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp ${IMGUI}/imgui_demo.cpp
  ${IMGUI}/backends/imgui_impl_dx11.cpp ${IMGUI}/backends/imgui_impl_win32.cpp
  libs/minhook/src/buffer.c libs/minhook/src/hook.c libs/minhook/src/trampoline.c libs/minhook/src/hde/hde32.c)
set_target_properties(AlienMod PROPERTIES PREFIX "" OUTPUT_NAME AlienModUI)
target_include_directories(AlienMod PRIVATE . ${IMGUI} ${IMGUI}/backends libs/minhook/include)
target_link_libraries(AlienMod PRIVATE winmm user32 gdi32 imm32 dwmapi advapi32 psapi ole32)  # d3dcompiler — LoadLibrary (standalone.cpp)

add_executable(AlienInjector inject/main.cpp)
target_link_libraries(AlienInjector PRIVATE shell32 user32)
set_target_properties(AlienInjector PROPERTIES OUTPUT_NAME AlienInjectorUI)

# установщик: находит игру, «Обзор…» — обычный выбор папки Проводника, ставит/убирает BML мода
add_executable(AlienModSetupWorker WIN32 setup/setup.cpp setup/setup.rc)
get_filename_component(setup_toolchain_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_file(ALIENMOD_ZSTD_LIBRARY NAMES libzstd.a zstd_static.lib HINTS "${setup_toolchain_bin}/../lib" REQUIRED)
find_path(ALIENMOD_ZSTD_INCLUDE zstd.h HINTS "${setup_toolchain_bin}/../include" REQUIRED)
target_include_directories(AlienModSetupWorker PRIVATE "${ALIENMOD_ZSTD_INCLUDE}")
target_link_libraries(AlienModSetupWorker PRIVATE "${ALIENMOD_ZSTD_LIBRARY}")
target_link_libraries(AlienModSetupWorker PRIVATE ole32 shell32 advapi32 uuid user32)
if(MSVC)
  target_link_options(AlienModSetupWorker PRIVATE /MANIFEST:NO)  # свой манифест — в setup.rc
endif()

set(setup_ui "${CMAKE_CURRENT_SOURCE_DIR}/setup/launcher")
add_custom_command(OUTPUT "${ALIENMOD_BINARY_DIR}/AlienModSetup.exe"
  COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File "${setup_ui}/build.ps1"
    -Output "${ALIENMOD_BINARY_DIR}/AlienModSetup.exe" -Intermediate "${CMAKE_CURRENT_BINARY_DIR}/setup-ui"
  DEPENDS "${setup_ui}/build.ps1" "${setup_ui}/Launcher.cs" "${setup_ui}/Launcher.xaml" "${setup_ui}/PosterTypography.cs"
    "${setup_ui}/Updater.cs" "${CMAKE_CURRENT_SOURCE_DIR}/version.h"
    "${setup_ui}/launcher.manifest" "${CMAKE_CURRENT_SOURCE_DIR}/setup/strings.h" "${setup_ui}/ui.tsv"
    "${setup_ui}/assets/Unbounded-Medium.ttf" "${setup_ui}/assets/Unbounded-SemiBold.ttf" "${setup_ui}/assets/Unbounded-OFL.txt"
    "${setup_ui}/assets/InterTight-Regular.ttf" "${setup_ui}/assets/InterTight-Medium.ttf"
    "${setup_ui}/assets/InterTight-SemiBold.ttf" "${setup_ui}/assets/InterTight-OFL.txt"
    "${setup_ui}/assets/OFL.txt" "${setup_ui}/assets/launcher.ico"
  VERBATIM)
add_custom_target(AlienModSetup ALL DEPENDS "${ALIENMOD_BINARY_DIR}/AlienModSetup.exe")
add_dependencies(AlienModSetup AlienModSetupWorker)

foreach(t AlienMod AlienInjector AlienModSetupWorker)
  if(MSVC)
    target_compile_options(${t} PRIVATE /utf-8 /W3 /EHsc /D_CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${t} PRIVATE -O2 -msse2 -mfpmath=sse -fno-strict-aliasing)
    target_link_options(${t} PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
endforeach()
if(NOT MSVC)
  target_link_options(AlienMod PRIVATE -Wl,--kill-at)  # экспорт AlienModUnload без @4 (его зовёт инжектор)
endif()

option(ALIENMOD_DEV_TOOLS "Enable experimental probes and file test driver" OFF)
if(ALIENMOD_DEV_TOOLS)
  target_compile_definitions(AlienMod PRIVATE ALIENMOD_DEV_TOOLS)
endif()
