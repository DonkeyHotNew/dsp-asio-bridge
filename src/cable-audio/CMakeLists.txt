add_library(cable_audio STATIC cable_audio.cpp cable_audio.h format_capture.cpp format_capture.h
            exclusive_capture.h vac_audio.cpp vac_audio.h vac_wire.h vac_capture.cpp vac_capture.h
            vac_clock.cpp vac_clock.h vac_wavert_capture.cpp vac_wavert_capture.h)
target_compile_features(cable_audio PUBLIC cxx_std_20)
target_include_directories(cable_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(cable_audio PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(cable_audio PUBLIC ole32 uuid PRIVATE advapi32 tdh ksuser)
if(MSVC)
    target_compile_options(cable_audio PRIVATE /W4 /WX /permissive- /utf-8)
endif()
