cmake_minimum_required(VERSION 3.22.1)

project(VortekRenderer)

set(WARNS "-Wno-unused-function -Wimplicit-function-declaration")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2 -fvisibility=hidden ${WARNS} -DVK_USE_PLATFORM_ANDROID_KHR")

include_directories(include)
include_directories(../winlator/include)

add_library(vortekrenderer SHARED
            src/main.c
            src/vk_object.c
            src/request_handler.c
            src/vulkan_helper.c
            src/vk_context.c
            src/resource_memory.c
            src/xwindow_swapchain.c
            src/texture_decoder.c
            src/shader_inspector.c
            src/async_pipeline_manager.c
            src/synchronization_object_manager.c)

target_link_libraries(vortekrenderer winlator log android)

if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    target_include_directories(vortekrenderer PRIVATE ../libadrenotools/include)
    target_link_libraries(vortekrenderer adrenotools)
else()
    target_compile_definitions(vortekrenderer PRIVATE WINLATOR_SYSTEM_VULKAN_ONLY=1)
    target_link_libraries(vortekrenderer dl)
endif()