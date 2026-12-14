add_executable(dsp_asio_bridge_launcher WIN32 launcher.cpp app.rc)
set_target_properties(dsp_asio_bridge_launcher PROPERTIES
    OUTPUT_NAME DspAsioBridge
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/launcher"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(dsp_asio_bridge_launcher PRIVATE "${bridge_resource_dir}")
target_compile_features(dsp_asio_bridge_launcher PRIVATE cxx_std_20)
target_compile_definitions(dsp_asio_bridge_launcher PRIVATE "$<$<BOOL:${BRIDGE_LOCALE_EN}>:BRIDGE_LOCALE_EN>")
target_compile_options(dsp_asio_bridge_launcher PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8>")
target_link_libraries(dsp_asio_bridge_launcher PRIVATE user32)

add_custom_target(dsp_asio_bridge_ui
    COMMAND "${CMAKE_COMMAND}" -E env --unset=LIB --unset=LIBPATH
            "${CMAKE_VS_MSBUILD_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/DspAsioBridge.vcxproj"
            /restore /nologo /verbosity:minimal /m /p:Configuration=$<CONFIG> /p:Platform=x64
            "/p:BridgeBuildRoot=${CMAKE_CURRENT_BINARY_DIR}/"
            "/p:BridgeVersion=${PROJECT_VERSION}"
            "/p:BridgeLocaleEn=$<BOOL:${BRIDGE_LOCALE_EN}>"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
    VERBATIM
)
add_dependencies(dsp_asio_bridge_ui dsp_asio_bridge_launcher)
foreach(runtime_component IN ITEMS dsp_asio_host dsp_vst3_editor dsp_vst3_proxy)
    add_dependencies(dsp_asio_bridge_ui ${runtime_component})
    add_custom_command(TARGET dsp_asio_bridge_ui POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${runtime_component}>"
                "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/$<TARGET_FILE_NAME:${runtime_component}>"
        VERBATIM
    )
endforeach()
