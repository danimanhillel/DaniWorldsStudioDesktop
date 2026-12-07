cmake_minimum_required(VERSION 3.16)
project(DaniWorldsStudioDesktop VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# SDL2
FetchContent_Declare(
    SDL2
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-2.30.8
    GIT_SHALLOW TRUE
)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(SDL2)

# Dear ImGui
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.5
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

find_package(OpenGL REQUIRED)

# FFmpeg - prefer user-provided paths
set(FFMPEG_INCLUDE_DIRS "" CACHE PATH "FFmpeg include directory")
set(FFMPEG_LIBRARIES "" CACHE STRING "FFmpeg libraries (semicolon-separated)")

set(HAVE_FFMPEG FALSE)
if(FFMPEG_INCLUDE_DIRS AND FFMPEG_LIBRARIES)
    set(HAVE_FFMPEG TRUE)
    message(STATUS "Using user-provided FFmpeg")
    get_filename_component(FFMPEG_ROOT "${FFMPEG_INCLUDE_DIRS}" DIRECTORY)
    if(EXISTS "${FFMPEG_ROOT}/lib/swresample.lib")
        list(APPEND FFMPEG_LIBRARIES "${FFMPEG_ROOT}/lib/swresample.lib")
        message(STATUS "Adding swresample: ${FFMPEG_ROOT}/lib/swresample.lib")
    endif()
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(FFMPEG QUIET libavcodec libavformat libavutil libswscale libswresample)
        if(FFMPEG_FOUND)
            set(HAVE_FFMPEG TRUE)
        endif()
    endif()
endif()

add_executable(DaniWorldsStudioDesktop
    src/main.cpp
    src/effects.cpp
    src/overlay_fx.cpp
    src/fx_plate.cpp
    src/trans_plates.cpp
    src/mask_shapes.cpp
    src/rife.cpp
    src/asr.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)

target_include_directories(DaniWorldsStudioDesktop PRIVATE
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)

add_custom_command(TARGET DaniWorldsStudioDesktop POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/models/mel80.bin"
        "$<TARGET_FILE_DIR:DaniWorldsStudioDesktop>/mel80.bin"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/models/multilingual.tiktoken"
        "$<TARGET_FILE_DIR:DaniWorldsStudioDesktop>/multilingual.tiktoken"
)

if(HAVE_FFMPEG)
    target_include_directories(DaniWorldsStudioDesktop PRIVATE ${FFMPEG_INCLUDE_DIRS})
    target_link_libraries(DaniWorldsStudioDesktop PRIVATE ${FFMPEG_LIBRARIES})
    target_compile_definitions(DaniWorldsStudioDesktop PRIVATE HAVE_FFMPEG)
    message(STATUS "FFmpeg enabled")
else()
    message(WARNING "FFmpeg not linked. Video preview will be limited.")
endif()

target_link_libraries(DaniWorldsStudioDesktop
    PRIVATE
    SDL2::SDL2-static
    OpenGL::GL
)

if(WIN32)
    target_link_libraries(DaniWorldsStudioDesktop PRIVATE SDL2::SDL2main windowscodecs)
    set_target_properties(DaniWorldsStudioDesktop PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(MSVC)
    # main.cpp is one large translation unit. MSVC 17.13 access-violates
    # (CL.exe -1073741819) in the SSA optimizer while building it at /O2.
    # The Visual Studio generator writes /O2 into <Optimization>, which is
    # emitted after AdditionalOptions, so a per-file /O1 there does not win.
    # src/main.cpp turns speed opts off with a pragma. /GL- keeps that pragma
    # from being ignored.
    target_compile_options(DaniWorldsStudioDesktop PRIVATE /bigobj /Zm500 /cgthreads1
        $<$<CONFIG:Release>:/d2SSAOptimizer->)
    set_source_files_properties(src/main.cpp PROPERTIES
        COMPILE_OPTIONS "$<$<CONFIG:Release>:/O1;/GL->")
endif()
