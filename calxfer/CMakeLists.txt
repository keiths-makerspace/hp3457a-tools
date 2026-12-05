cmake_minimum_required(VERSION 3.20)
project(calxfer VERSION 0.1 LANGUAGES C CXX)

# HP 3457A cal RAM backup/restore through a Prologix adapter.
#   calxfer      the GUI (FLTK)
#   calxfer-cli  the same operations from a terminal
#   test_core    unit tests (ctest)
#
# FLTK is downloaded and built with the project (static, nothing to install), unless
# -DCALXFER_SYSTEM_FLTK=ON uses an installed FLTK 1.4.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # static CRT: one .exe
  set(CALXFER_WARN /W4 /utf-8 /external:anglebrackets /external:W0)   # not FLTK's headers
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  set(CALXFER_WARN -Wall -Wextra)
endif()

add_library(calcore STATIC src/calimage.cpp src/link.cpp src/meter.cpp)
target_include_directories(calcore PUBLIC src)
target_compile_options(calcore PUBLIC ${CALXFER_WARN})   # our code only, not FLTK's
if(WIN32)
  target_link_libraries(calcore PUBLIC ws2_32)
endif()
find_package(Threads REQUIRED)
target_link_libraries(calcore PUBLIC Threads::Threads)

add_executable(calxfer-cli src/cli.cpp)
target_link_libraries(calxfer-cli PRIVATE calcore)

enable_testing()
add_executable(test_core tests/test_core.cpp)
target_link_libraries(test_core PRIVATE calcore)
add_test(NAME core COMMAND test_core)

option(CALXFER_GUI "Build the FLTK GUI" ON)
option(CALXFER_SYSTEM_FLTK "Use an installed FLTK instead of downloading it" OFF)
if(CALXFER_GUI)
  if(CALXFER_SYSTEM_FLTK)
    find_package(FLTK 1.4 CONFIG REQUIRED)
  else()
    include(FetchContent)
    set(FLTK_BUILD_TEST OFF CACHE BOOL "" FORCE)
    set(FLTK_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(FLTK_BUILD_FLUID OFF CACHE BOOL "" FORCE)
    set(FLTK_BUILD_FLTK_OPTIONS OFF CACHE BOOL "" FORCE)
    set(FLTK_BUILD_GL OFF CACHE BOOL "" FORCE)
    set(FLTK_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(FLTK_MSVC_RUNTIME_DLL OFF CACHE BOOL "" FORCE)       # static CRT, like the rest
    set(FLTK_BACKEND_WAYLAND OFF CACHE BOOL "" FORCE)        # Linux: X11 only (fewer -dev packages)
    set(FLTK_USE_SYSTEM_LIBJPEG OFF CACHE BOOL "" FORCE)
    set(FLTK_USE_SYSTEM_LIBPNG OFF CACHE BOOL "" FORCE)
    set(FLTK_USE_SYSTEM_ZLIB OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(fltk
      GIT_REPOSITORY https://github.com/fltk/fltk.git
      GIT_TAG release-1.4.5
      GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(fltk)
  endif()
  add_executable(calxfer WIN32 MACOSX_BUNDLE src/gui.cpp)
  target_link_libraries(calxfer PRIVATE calcore fltk::fltk)
endif()
