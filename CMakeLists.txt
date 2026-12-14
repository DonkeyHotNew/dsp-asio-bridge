cmake_minimum_required(VERSION 4.2)
project(dsp_asio_bridge VERSION 1.0.2 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build DSP ASIO Bridge with MSVC for Windows x64.")
endif()

option(BRIDGE_LOCALE_EN "Build English (US) startup UI and PE resources" OFF)
option(DSP_BRIDGE_BUILD_WINUI "Enable the native WinUI 3 application" OFF)
set(ASIO_SDK_ROOT "" CACHE PATH "Path to Steinberg ASIO SDK 2.3.4 (ASIOSDK directory)")
set(VST3_SDK_ROOT "" CACHE PATH "Path to Steinberg VST 3 SDK v3.8.1_build_84")
if(NOT ASIO_SDK_ROOT OR NOT EXISTS "${ASIO_SDK_ROOT}/common/iasiodrv.h")
    message(FATAL_ERROR "Set ASIO_SDK_ROOT to Steinberg ASIO SDK 2.3.4 containing common/iasiodrv.h.")
endif()
if(NOT VST3_SDK_ROOT OR NOT EXISTS "${VST3_SDK_ROOT}/CMakeLists.txt" OR
   NOT EXISTS "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp")
    message(FATAL_ERROR "Set VST3_SDK_ROOT to Steinberg VST 3 SDK v3.8.1_build_84 with its build submodules.")
endif()
if(NOT EXISTS "${VST3_SDK_ROOT}/cmake/modules/SMTG_VST3_SDK.cmake" OR
   NOT EXISTS "${VST3_SDK_ROOT}/base/source/fobject.cpp" OR
   NOT EXISTS "${VST3_SDK_ROOT}/pluginterfaces/base/funknown.h")
    message(FATAL_ERROR "VST3_SDK_ROOT must include the SDK cmake, base and pluginterfaces submodules.")
endif()

set(bridge_resource_dir "${CMAKE_CURRENT_BINARY_DIR}/app-resources")
file(GENERATE OUTPUT "${bridge_resource_dir}/BridgeBuildInfo.h" CONTENT
    "#define BRIDGE_APP_VERSION L\"${PROJECT_VERSION}\"\n#define BRIDGE_VERSION_NUMBERS ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0\n")

foreach(path IN ITEMS "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}" "${ASIO_SDK_ROOT}" "${VST3_SDK_ROOT}")
    add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/d1trimfile:${path}>")
endforeach()
add_link_options("$<$<CONFIG:Release>:/PDBALTPATH:%_PDB%>")

add_subdirectory(src/cable-audio)
add_subdirectory(src/vst3-editor)
add_subdirectory(tools/xt-asio-check)

if(DSP_BRIDGE_BUILD_WINUI)
    if(NOT CMAKE_VS_MSBUILD_COMMAND OR NOT CMAKE_VS_PLATFORM_NAME STREQUAL "x64")
        message(FATAL_ERROR "Use the Visual Studio x64 generator for the WinUI 3 application.")
    endif()
    add_subdirectory(src/winui)
endif()
