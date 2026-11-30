cmake_minimum_required(VERSION 3.23)
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")
endif()
project(FrameViewer VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets Multimedia)
find_package(Threads REQUIRED)
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL AND (NOT WrapOpenGL_AGL OR WrapOpenGL_AGL MATCHES "^/System/Library/"))
    # Qt 6.8's FindWrapOpenGL adds a legacy framework absent in recent SDKs.
    get_target_property(gl_links WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    list(REMOVE_ITEM gl_links "-framework AGL" "${WrapOpenGL_AGL}")
    set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${gl_links}")
endif()

# Shared FFmpeg SDKs export the same header and library names on both platforms.
find_path(FFMPEG_INCLUDE_DIR NAMES libavcodec/avcodec.h REQUIRED)
set(FFMPEG_LIBRARIES "")
foreach(component IN ITEMS avformat avcodec swscale avutil)
    string(TOUPPER "${component}" upper_component)
    # Qt Multimedia may ship its own incompatible FFmpeg binaries.
    find_library(FFMPEG_${upper_component}_LIBRARY NAMES ${component}
        PATHS "${FFMPEG_INCLUDE_DIR}/../lib" NO_DEFAULT_PATH REQUIRED)
    list(APPEND FFMPEG_LIBRARIES "${FFMPEG_${upper_component}_LIBRARY}")
endforeach()

file(GLOB_RECURSE REVIEW_SOURCES CONFIGURE_DEPENDS
    "src/app/*.cpp" "src/app/*.h" "src/media/*.cpp" "src/media/*.h"
    "src/view/*.cpp" "src/view/*.h")
add_library(review_core STATIC ${REVIEW_SOURCES})
target_compile_definitions(review_core PRIVATE FRAMEVIEWER_VERSION="${PROJECT_VERSION}")
target_include_directories(review_core PUBLIC src PRIVATE "${FFMPEG_INCLUDE_DIR}")
target_link_libraries(review_core PUBLIC Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets
    Qt6::Multimedia Threads::Threads ${FFMPEG_LIBRARIES})
if(APPLE)
    enable_language(OBJCXX)
    target_sources(review_core PRIVATE src/app/GraphicsAdapters.mm)
    set_source_files_properties(src/app/GraphicsAdapters.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(review_core PRIVATE "-framework Metal" "-framework Foundation")
elseif(WIN32)
    target_link_libraries(review_core PRIVATE dxgi)
endif()
if(MSVC)
    target_compile_options(review_core PUBLIC /utf-8 /Zc:__cplusplus)
    target_compile_definitions(review_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

qt_add_executable(FrameViewer WIN32 MACOSX_BUNDLE src/main.cpp)
target_link_libraries(FrameViewer PRIVATE review_core)
if(MSVC)
    # Keep optimized release builds debuggable with their matching private PDB.
    foreach(target IN ITEMS review_core FrameViewer)
        target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:/Z7>")
    endforeach()
    target_link_options(FrameViewer PRIVATE "$<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF>")
endif()
set_target_properties(FrameViewer PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "local.frameviewer.player"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    INSTALL_RPATH "@executable_path/../Frameworks")

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(decoder_reference tests/decoder_reference.cpp)
    target_link_libraries(decoder_reference PRIVATE review_core)
    add_executable(review_test tests/review_test.cpp)
    target_link_libraries(review_test PRIVATE review_core Qt6::Test)
    add_test(NAME review COMMAND review_test "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME tooltip COMMAND review_test --tooltip)
    add_executable(about_test tests/about_test.cpp)
    target_link_libraries(about_test PRIVATE review_core Qt6::Test)
    add_test(NAME about COMMAND about_test "${CMAKE_CURRENT_SOURCE_DIR}/ExampleVideos/frame24.mp4")
    add_executable(pencil_test tests/pencil_test.cpp)
    target_link_libraries(pencil_test PRIVATE review_core Qt6::Test)
    add_test(NAME pencil COMMAND pencil_test "${CMAKE_CURRENT_SOURCE_DIR}/ExampleVideos/frame24.mp4")
    add_executable(pencil_scene tests/pencil_scene_test.cpp)
    target_link_libraries(pencil_scene PRIVATE review_core Qt6::Test)
    add_test(NAME pencil_scene COMMAND pencil_scene)
    if(WIN32)
        # Exercise the native Windows tooltip, even when other GUI tests run offscreen.
        set_tests_properties(tooltip PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows;FRAMEVIEWER_SOFTWARE_RENDER=1")
        set_tests_properties(about PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    set(ffmpeg_tool_paths "${FFMPEG_INCLUDE_DIR}/../tools/ffmpeg" "${FFMPEG_INCLUDE_DIR}/../bin")
    find_program(FFMPEG_CLI ffmpeg HINTS ${ffmpeg_tool_paths})
    find_program(FFPROBE_CLI ffprobe HINTS ${ffmpeg_tool_paths})
    if(FFMPEG_CLI AND FFPROBE_CLI)
        add_executable(mixed_timing_test tests/mixed_timing_test.cpp)
        target_link_libraries(mixed_timing_test PRIVATE review_core)
        add_test(NAME mixed_timing COMMAND mixed_timing_test "${FFMPEG_CLI}" "${FFPROBE_CLI}")
        set_tests_properties(mixed_timing PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        add_test(NAME decoder_reference COMMAND decoder_reference
            "${FFMPEG_CLI}" "${FFPROBE_CLI}" "${CMAKE_CURRENT_SOURCE_DIR}/ExampleVideos")
    endif()
endif()
