cmake_minimum_required(VERSION 3.22.1)
project(framegen CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Shaders are compiled to C initialiser lists and included by the file that uses them.
find_program(GLSLC glslc HINTS ${ANDROID_NDK}/shader-tools/${ANDROID_HOST_TAG}
             NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(SPIRV)
foreach(shader fullscreen.vert blit.frag burn.comp
               fg_ingest.comp fg_down.comp fg_match.comp fg_median.comp fg_field.comp fg_fill.comp fg_tiles.comp
               fg_warp.comp)
    set(source ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader})
    set(output ${CMAKE_CURRENT_BINARY_DIR}/${shader}.inc)
    add_custom_command(OUTPUT ${output}
                       COMMAND ${GLSLC} --target-env=vulkan1.1 -O -mfmt=c ${source} -o ${output}
                       DEPENDS ${source}
                       VERBATIM)
    list(APPEND SPIRV ${output})
endforeach()

add_library(framegen SHARED
            jni.cpp mirror.cpp vk_context.cpp burn.cpp calibrate.cpp calibrator.cpp geometry.cpp marker.cpp report.cpp
            stats.cpp mirror_framegen.cpp engine/framegen.cpp engine/pacer.cpp engine/lock_pacer.cpp
            engine/frame_stats.cpp ${SPIRV})
target_include_directories(framegen PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(framegen PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
# Vulkan structs are written with designated initialisers; the fields left out are meant to be zero.
target_compile_options(framegen PRIVATE -Wall -Wextra -Wno-missing-designated-field-initializers)
target_link_libraries(framegen android nativewindow mediandk vulkan log sync)
