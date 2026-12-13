cmake_minimum_required(VERSION 3.24)
project(GSimmouse VERSION 0.2.0 LANGUAGES CXX)

if (NOT WIN32)
  message(FATAL_ERROR "GSimmouse 仅支持 Windows")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
set(GSIM_BUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build" CACHE PATH "build.ps1 生成的资源目录")
if (NOT EXISTS "${GSIM_BUILD_DIR}/mouse01_svg.inc" OR
    NOT EXISTS "${GSIM_BUILD_DIR}/script_schema.inc" OR
    NOT EXISTS "${GSIM_BUILD_DIR}/defaults_json.inc" OR
    NOT EXISTS "${GSIM_BUILD_DIR}/reicon_license.inc" OR
    NOT EXISTS "${GSIM_BUILD_DIR}/reicon_font.inc")
  message(FATAL_ERROR "请先运行 pwsh build.ps1 生成 build/*.inc 资源")
endif()

set(GSIM_CORE_SOURCES
  src/backends.cpp src/colors.cpp src/expr.cpp src/key_overlay.cpp src/keyboard.cpp src/multi_mouse.cpp
  src/live.cpp src/render.cpp src/schema.cpp src/script.cpp src/timeline.cpp src/trace.cpp src/win32.cpp)
add_library(gsimmouse-core STATIC ${GSIM_CORE_SOURCES})
target_include_directories(gsimmouse-core PUBLIC include PRIVATE src "${GSIM_BUILD_DIR}")
target_compile_definitions(gsimmouse-core PRIVATE NOMINMAX UNICODE _UNICODE)
target_link_libraries(gsimmouse-core PUBLIC d2d1 user32 gdi32 ole32 oleaut32 advapi32 winhttp winmm windowscodecs d3d11 dxgi dcomp)

add_executable(gsim-cpp src/main.cpp)
target_include_directories(gsim-cpp PRIVATE src "${GSIM_BUILD_DIR}")
target_compile_definitions(gsim-cpp PRIVATE NOMINMAX UNICODE _UNICODE)
target_link_libraries(gsim-cpp PRIVATE gsimmouse-core)

include(GNUInstallDirs)
install(TARGETS gsimmouse-core gsim-cpp ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES src/backends.h src/expr.h src/json.h src/keyboard.h src/live.h src/multi_mouse.h src/render.h src/schema.h src/script.h src/svg.h src/timeline.h src/trace.h src/win32.h
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/gsimmouse/detail")
install(FILES README.md VERSION assets/ReiconFont-LICENSE.txt DESTINATION .)
