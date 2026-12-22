cmake_minimum_required(VERSION 3.20)
project(LibreSource VERSION 0.7.0 LANGUAGES CXX)

option(LIBRESOURCE_BUILD_TESTS "Build LibreSource tests" ON)
option(LIBRESOURCE_ENABLE_VULKAN "Build the Vulkan device bootstrap when the SDK is available" ON)
option(LIBRESOURCE_ENABLE_SDL_VIEWER "Build the SDL3 graphical map browser and interactive BSP viewer when SDL3 is available" ON)
option(LIBRESOURCE_ENABLE_LZMA "Decode Source LZMA-compressed BSP lumps when liblzma is available" ON)
option(LIBRESOURCE_ENABLE_ZLIB "Decode deflated BSP pakfile entries when zlib is available" ON)

add_library(libresource_core
    src/libresource/vpk.cpp
    src/libresource/filesystem.cpp
    src/libresource/bsp.cpp
    src/libresource/bsp_ambient.cpp
    src/libresource/bsp_geometry.cpp
    src/libresource/entities.cpp
    src/libresource/bsp_entities.cpp
    src/libresource/material.cpp
    src/libresource/vtf.cpp
    src/libresource/bsp_visibility.cpp
    src/libresource/bsp_pakfile.cpp
    src/libresource/studio_model.cpp
    src/libresource/model_scene.cpp
    src/libresource/player_controller.cpp
    src/render/realtime_scene.cpp
)
target_include_directories(libresource_core PUBLIC include)
target_compile_features(libresource_core PUBLIC cxx_std_20)
set_target_properties(libresource_core PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(libresource_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(libresource_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

if(LIBRESOURCE_ENABLE_LZMA)
    find_package(LibLZMA QUIET)
    if(LibLZMA_FOUND)
        target_link_libraries(libresource_core PUBLIC LibLZMA::LibLZMA)
        target_compile_definitions(libresource_core PUBLIC LIBRESOURCE_HAS_LZMA=1)
    else()
        message(STATUS "liblzma not found; compressed BSP lump decoding disabled")
    endif()
endif()

if(LIBRESOURCE_ENABLE_ZLIB)
    find_package(ZLIB QUIET)
    if(ZLIB_FOUND)
        target_link_libraries(libresource_core PUBLIC ZLIB::ZLIB)
        target_compile_definitions(libresource_core PUBLIC LIBRESOURCE_HAS_ZLIB=1)
    else()
        message(STATUS "zlib not found; deflated BSP pakfile entries will be unavailable")
    endif()
endif()

set(LIBRESOURCE_VULKAN_RENDERER_AVAILABLE OFF)
if(LIBRESOURCE_ENABLE_VULKAN)
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        target_sources(libresource_core PRIVATE src/render/vulkan_context.cpp)
        target_link_libraries(libresource_core PUBLIC Vulkan::Vulkan)
        target_compile_definitions(libresource_core PUBLIC LIBRESOURCE_HAS_VULKAN=1)
        find_program(LIBRESOURCE_GLSLC NAMES glslc)
        if(LIBRESOURCE_GLSLC)
            set(LIBRESOURCE_SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
            file(MAKE_DIRECTORY "${LIBRESOURCE_SHADER_OUTPUT_DIR}")
            foreach(shader IN ITEMS map.vert map.frag realtime.vert realtime.frag sky.vert sky.frag water.vert water.frag)
                add_custom_command(
                    OUTPUT "${LIBRESOURCE_SHADER_OUTPUT_DIR}/${shader}.spv"
                    COMMAND "${LIBRESOURCE_GLSLC}" --target-env=vulkan1.0
                            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}"
                            -o "${LIBRESOURCE_SHADER_OUTPUT_DIR}/${shader}.spv"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}"
                    VERBATIM
                )
                list(APPEND LIBRESOURCE_SHADER_OUTPUTS "${LIBRESOURCE_SHADER_OUTPUT_DIR}/${shader}.spv")
            endforeach()
            add_custom_target(libresource_shaders DEPENDS ${LIBRESOURCE_SHADER_OUTPUTS})
            add_dependencies(libresource_core libresource_shaders)
            target_sources(libresource_core PRIVATE src/render/offscreen_renderer.cpp src/render/material_descriptors.cpp
                src/render/texture_upload.cpp)
            target_compile_definitions(libresource_core
                PUBLIC LIBRESOURCE_HAS_VULKAN_RENDERER=1
                PRIVATE LIBRESOURCE_SHADER_DIR="${LIBRESOURCE_SHADER_OUTPUT_DIR}"
            )
            set(LIBRESOURCE_VULKAN_RENDERER_AVAILABLE ON)
        else()
            message(STATUS "glslc not found; Vulkan device bootstrap enabled, BSP Vulkan rendering disabled")
        endif()
    else()
        message(STATUS "Vulkan SDK not found; building data tools without the Vulkan backend")
    endif()
endif()

add_library(libresource_audio STATIC
    src/audio/miniaudio_impl.cpp
    src/audio/menu_audio.cpp
)
target_include_directories(libresource_audio PUBLIC include PRIVATE third_party/miniaudio)
target_compile_features(libresource_audio PUBLIC cxx_std_20)
set_target_properties(libresource_audio PROPERTIES CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
target_link_libraries(libresource_audio PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
    target_link_libraries(libresource_audio PRIVATE m)
endif()
if(MSVC)
    set_source_files_properties(src/audio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "/w")
else()
    set_source_files_properties(src/audio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
endif()

add_executable(libresource src/main.cpp src/app/launch_menu.cpp src/app/map_preview.cpp src/app/gui_launcher.cpp)
target_link_libraries(libresource PRIVATE libresource_core libresource_audio Threads::Threads)

if(LIBRESOURCE_ENABLE_SDL_VIEWER)
    find_package(SDL3 CONFIG QUIET)
    if(TARGET SDL3::SDL3)
        target_link_libraries(libresource PRIVATE SDL3::SDL3)
        target_compile_definitions(libresource PRIVATE LIBRESOURCE_HAS_SDL3=1)
        if(LIBRESOURCE_VULKAN_RENDERER_AVAILABLE)
            target_sources(libresource PRIVATE src/app/sdl_viewer.cpp src/render/realtime_renderer.cpp)
            target_compile_definitions(libresource PRIVATE
                LIBRESOURCE_HAS_SDL3_VIEWER=1
                LIBRESOURCE_SHADER_DIR="${LIBRESOURCE_SHADER_OUTPUT_DIR}"
            )
            message(STATUS "SDL3 and Vulkan renderer found; interactive BSP preview enabled")
        else()
            message(STATUS "SDL3 found; graphical map browser enabled, interactive preview needs Vulkan and glslc")
        endif()
    else()
        message(STATUS "SDL3 not found; graphical map browser and interactive preview disabled")
    endif()
endif()

if(LIBRESOURCE_BUILD_TESTS)
    enable_testing()
    if(LIBRESOURCE_VULKAN_RENDERER_AVAILABLE)
        add_executable(libresource_lightmap_render_tests tests/lightmap_render_tests.cpp)
        target_link_libraries(libresource_lightmap_render_tests PRIVATE libresource_core)
        add_test(NAME libresource_lightmap_render_tests COMMAND libresource_lightmap_render_tests)
        add_test(NAME libresource_trilinear_tests COMMAND libresource_lightmap_render_tests)
        set_tests_properties(libresource_trilinear_tests PROPERTIES ENVIRONMENT "LIBRESOURCE_ANISOTROPY=1")
        set_tests_properties(libresource_lightmap_render_tests libresource_trilinear_tests PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    foreach(test_name IN ITEMS vpk filesystem bsp player pakfile material vtf visibility model static_props sky water)
        add_executable(libresource_${test_name}_tests tests/${test_name}_tests.cpp)
        target_link_libraries(libresource_${test_name}_tests PRIVATE libresource_core)
        add_test(NAME libresource_${test_name}_tests COMMAND libresource_${test_name}_tests)
    endforeach()
    add_executable(libresource_realtime_scene_tests tests/realtime_scene_tests.cpp)
    target_link_libraries(libresource_realtime_scene_tests PRIVATE libresource_core)
    add_test(NAME libresource_realtime_scene_tests COMMAND libresource_realtime_scene_tests)
    add_executable(libresource_map_preview_tests tests/map_preview_tests.cpp src/app/map_preview.cpp)
    target_link_libraries(libresource_map_preview_tests PRIVATE libresource_core)
    add_test(NAME libresource_map_preview_tests COMMAND libresource_map_preview_tests)
    if(LIBRESOURCE_ENABLE_SDL_VIEWER AND TARGET SDL3::SDL3)
        add_executable(libresource_gui_lifecycle_tests tests/gui_lifecycle_tests.cpp
            src/app/gui_launcher.cpp src/app/map_preview.cpp)
        target_compile_definitions(libresource_gui_lifecycle_tests PRIVATE
            LIBRESOURCE_HAS_SDL3=1 LIBRESOURCE_HAS_SDL3_VIEWER=1)
        target_link_libraries(libresource_gui_lifecycle_tests PRIVATE libresource_core SDL3::SDL3 Threads::Threads)
        set(gui_fixture "${CMAKE_CURRENT_BINARY_DIR}/gui-lifecycle-fixture")
        add_test(NAME libresource_gui_lifecycle_tests COMMAND libresource_gui_lifecycle_tests "${gui_fixture}")
        set_tests_properties(libresource_gui_lifecycle_tests PROPERTIES TIMEOUT 15
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_RENDER_DRIVER=software;XDG_CONFIG_HOME=${gui_fixture};APPDATA=${gui_fixture}")
    endif()
    set(LIBRESOURCE_LAUNCH_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/launch-menu-fixture")
    file(MAKE_DIRECTORY "${LIBRESOURCE_LAUNCH_FIXTURE}/hl2")
    file(WRITE "${LIBRESOURCE_LAUNCH_FIXTURE}/hl2/gameinfo.txt" "\"GameInfo\" { \"game\" \"Launch Menu Test Game\" }\n")
    add_test(NAME libresource_launch_menu_install_root
        COMMAND libresource launch-smoke "${LIBRESOURCE_LAUNCH_FIXTURE}")
    add_test(NAME libresource_launch_menu_game_folder
        COMMAND libresource launch-smoke "${LIBRESOURCE_LAUNCH_FIXTURE}/hl2")
    set_tests_properties(libresource_launch_menu_install_root libresource_launch_menu_game_folder PROPERTIES
        PASS_REGULAR_EXPRESSION "Launch Menu Test Game" TIMEOUT 15)
endif()
