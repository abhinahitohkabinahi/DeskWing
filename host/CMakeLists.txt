cmake_minimum_required(VERSION 3.20)
project(DeskWingHost LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Setup must also run on a clean PC without the Visual C++ redistributable.
add_executable(deskwing-driver-setup ../installer/driver_setup.cpp driver_broker.cpp)
target_compile_definitions(deskwing-driver-setup PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(deskwing-driver-setup PRIVATE setupapi newdev)
set_property(TARGET deskwing-driver-setup PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_executable(deskwing-amyuni-setup ../installer/driver_setup.cpp)
target_compile_definitions(deskwing-amyuni-setup PRIVATE DESKWING_AMYUNI WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(deskwing-amyuni-setup PRIVATE setupapi newdev cfgmgr32)
set_property(TARGET deskwing-amyuni-setup PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(deskwing-host
    main.cpp
    h264_encoder.cpp
    dxgi_capture.cpp
    input_injector.cpp
    named_pipe_server.cpp
    trust_store.cpp
    tls_transport.cpp
    lan_discovery.cpp
    usb_aoa.cpp
    window_capture.cpp
    display_topology.cpp
    amyuni_display.cpp
    driver_broker.cpp
    audio_capture.cpp
    web_viewer_server.cpp
)

target_include_directories(deskwing-host PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../protocol
)

target_link_libraries(deskwing-host PRIVATE
    d3d11
    dxgi
    mfplat
    mfuuid
    mfreadwrite
    mf
    ws2_32
    winmm
    secur32
    crypt32
    bcrypt
    setupapi
    cfgmgr32
    dwmapi
    ole32
)

target_compile_definitions(deskwing-host PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)
