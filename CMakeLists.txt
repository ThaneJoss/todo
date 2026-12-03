cmake_minimum_required(VERSION 3.24)
set(DESKTOPTODO_VERSION "1.0.0" CACHE STRING "DesktopTodo version (major.minor.patch)")
if(NOT DESKTOPTODO_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "DESKTOPTODO_VERSION must be major.minor.patch")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(DesktopTodo VERSION ${DESKTOPTODO_VERSION} LANGUAGES C CXX RC)
if(NOT WIN32)
    message(FATAL_ERROR "DesktopTodo requires a Windows target")
endif()

include(FetchContent)
set(DESKTOPTODO_SQLITE_ARCHIVE "" CACHE FILEPATH "Use this official SQLite amalgamation ZIP offline")
set(sqlite_url "https://sqlite.org/2026/sqlite-amalgamation-3540100.zip")
if(DESKTOPTODO_SQLITE_ARCHIVE)
    set(sqlite_url "${DESKTOPTODO_SQLITE_ARCHIVE}")
endif()
FetchContent_Declare(sqlite_amalgamation
    URL "${sqlite_url}"
    URL_HASH SHA256=0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(sqlite_amalgamation)
add_library(sqlite3 STATIC "${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c")
target_include_directories(sqlite3 PUBLIC "${sqlite_amalgamation_SOURCE_DIR}")

configure_file(src/version.h.in generated/desktop_todo_version.h @ONLY)
configure_file(src/app.manifest generated/desktop_todo.manifest @ONLY)

add_executable(DesktopTodo WIN32
    src/app.cpp src/app.rc src/accessibility_guids.cpp src/desktop_wallpaper.cpp
    src/glass_canvas.cpp src/glass_controls.cpp src/task_list_view.cpp src/widget_surface.cpp src/layered_presenter.cpp)
target_include_directories(DesktopTodo PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(DesktopTodo PRIVATE cxx_std_17)
target_compile_definitions(DesktopTodo PRIVATE UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)
target_link_libraries(DesktopTodo PRIVATE sqlite3 comctl32 user32 gdi32 gdiplus windowscodecs advapi32 imm32 shell32 ole32 oleacc oleaut32 uuid)
set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app.ico"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/desktop_todo_version.h"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/desktop_todo.manifest")

if(MSVC)
    target_compile_options(DesktopTodo PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
    # The resource script embeds the application's DPI and common-controls manifest.
    target_link_options(DesktopTodo PRIVATE /MANIFEST:NO)
elseif(MINGW)
    target_link_options(DesktopTodo PRIVATE -municode -static)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(desktop_todo_ui_smoke tests/ui_smoke.cpp)
    add_executable(desktop_todo_transparency tests/transparency.cpp)
    foreach(test_target IN ITEMS desktop_todo_ui_smoke desktop_todo_transparency)
        target_compile_features(${test_target} PRIVATE cxx_std_17)
        target_compile_definitions(${test_target} PRIVATE UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)
        target_link_libraries(${test_target} PRIVATE user32 gdi32 advapi32 comctl32 oleacc oleaut32 ole32 uuid)
        if(MSVC)
            target_compile_options(${test_target} PRIVATE /utf-8)
        elseif(MINGW)
            target_link_options(${test_target} PRIVATE -municode -static)
        endif()
    endforeach()
    add_executable(desktop_todo_lens_optics tests/lens_optics.cpp src/glass_canvas.cpp)
    target_include_directories(desktop_todo_lens_optics PRIVATE src)
    target_compile_features(desktop_todo_lens_optics PRIVATE cxx_std_17)
    target_compile_definitions(desktop_todo_lens_optics PRIVATE UNICODE _UNICODE)
    target_link_libraries(desktop_todo_lens_optics PRIVATE gdiplus gdi32)
    if(MSVC)
        target_compile_options(desktop_todo_lens_optics PRIVATE /utf-8)
    elseif(MINGW)
        target_link_options(desktop_todo_lens_optics PRIVATE -static)
    endif()
    add_test(NAME lens_optics COMMAND desktop_todo_lens_optics)
    add_test(NAME ui_smoke COMMAND desktop_todo_ui_smoke $<TARGET_FILE:DesktopTodo>)
    add_test(NAME transparency COMMAND desktop_todo_transparency $<TARGET_FILE:DesktopTodo>)
    set_tests_properties(ui_smoke PROPERTIES TIMEOUT 60)
    set_tests_properties(transparency PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
endif()
