add_executable(dsp_asio_host
    bridge-asio-host.cpp
    vac-calibration.cpp
    ../../src/vst3-chain/vst3_chain.cpp
    ../../src/winui/app.rc
)
target_compile_features(dsp_asio_host PRIVATE cxx_std_20)
set_target_properties(dsp_asio_host PROPERTIES CXX_EXTENSIONS NO)
target_compile_definitions(dsp_asio_host PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    BRIDGE_WITH_VST3_EDITOR BRIDGE_ASIO_HOST_RESOURCE
    "$<$<BOOL:${BRIDGE_LOCALE_EN}>:BRIDGE_LOCALE_EN>")
target_include_directories(dsp_asio_host PRIVATE
    "${ASIO_SDK_ROOT}/common"
    "${bridge_resource_dir}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/winui"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/vst3-chain")
target_compile_options(dsp_asio_host PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8>")
target_link_libraries(dsp_asio_host PRIVATE cable_audio bridge_vst3_protocol avrt ole32 user32)
