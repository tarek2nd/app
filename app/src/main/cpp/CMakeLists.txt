cmake_minimum_required(VERSION 3.22.1)

if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    add_subdirectory(libadrenotools)
    add_subdirectory(midihandler)
else()
    add_library(midihandler SHARED midihandler/midihandler_stub.c)
endif()

add_subdirectory(winlator)
add_subdirectory(vortekrenderer)
add_subdirectory(virglrenderer)
add_subdirectory(gladiorenderer)