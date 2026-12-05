cmake_minimum_required(VERSION 3.21)
project(Tempest4000VR VERSION 1.0.0 LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Tempest 4000 requires a Win32 build with the Microsoft C++ toolchain.")
endif()

include(FetchContent)
set(BUILD_TESTING OFF CACHE BOOL "Build OpenXR SDK tests")
set(DYNAMIC_LOADER OFF CACHE BOOL "Build a shared OpenXR loader")
FetchContent_Declare(openxr_sdk
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG 24a1f2b92d212501a2b1b8d30ffd53abf55fcfa8
    GIT_SUBMODULES ""
)
FetchContent_MakeAvailable(openxr_sdk)

add_library(t4k_openxr SHARED src/openxr_bridge.cpp)
target_compile_features(t4k_openxr PRIVATE cxx_std_17)
target_compile_definitions(t4k_openxr PRIVATE NOMINMAX)
target_link_libraries(t4k_openxr PRIVATE openxr_loader d3d11 dxgi)

add_executable(t4k_xr_preflight src/xr_preflight.cpp)
target_link_libraries(t4k_xr_preflight PRIVATE t4k_openxr openxr_loader d3d11 dxgi)
