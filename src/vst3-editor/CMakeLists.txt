set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
add_subdirectory("${VST3_SDK_ROOT}" "${PROJECT_BINARY_DIR}/vst3-sdk" EXCLUDE_FROM_ALL)

set(module_source "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp")
set_source_files_properties("${module_source}" PROPERTIES COMPILE_OPTIONS "/Zc:char8_t-"
    COMPILE_DEFINITIONS _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)

function(bridge_vst3_target name)
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_compile_definitions(${name} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_compile_options(${name} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8>")
    target_include_directories(${name} SYSTEM PRIVATE "${VST3_SDK_ROOT}")
endfunction()

add_library(bridge_vst3_target_host STATIC target.cpp state.cpp editor_window.cpp
    "${module_source}" "${VST3_SDK_ROOT}/public.sdk/source/common/memorystream.cpp")
bridge_vst3_target(bridge_vst3_target_host)
target_link_libraries(bridge_vst3_target_host PUBLIC sdk_hosting ole32 user32 dwmapi shell32)

add_library(bridge_vst3_protocol STATIC protocol.cpp ../vst3-chain/vst3_chain.cpp)
target_compile_features(bridge_vst3_protocol PUBLIC cxx_std_20)
bridge_vst3_target(bridge_vst3_protocol)
target_link_libraries(bridge_vst3_protocol PUBLIC crypt32)

add_library(dsp_vst3_proxy MODULE proxy.cpp bridge-vst3.rc "${VST3_SDK_ROOT}/public.sdk/source/main/dllmain.cpp")
bridge_vst3_target(dsp_vst3_proxy)
target_link_libraries(dsp_vst3_proxy PRIVATE bridge_vst3_target_host bridge_vst3_protocol sdk)
target_compile_definitions(dsp_vst3_proxy PRIVATE BRIDGE_VST3_VERSION="${PROJECT_VERSION}")
target_include_directories(dsp_vst3_proxy PRIVATE "${bridge_resource_dir}" "../winui")
set_target_properties(dsp_vst3_proxy PROPERTIES PREFIX "" SUFFIX ".vst3")

add_executable(dsp_vst3_editor editor_main.cpp response.cpp bridge-vst3.rc)
bridge_vst3_target(dsp_vst3_editor)
target_link_libraries(dsp_vst3_editor PRIVATE bridge_vst3_target_host bridge_vst3_protocol)
target_compile_definitions(dsp_vst3_editor PRIVATE BRIDGE_VST3_EDITOR)
target_include_directories(dsp_vst3_editor PRIVATE "${bridge_resource_dir}" "../winui")
