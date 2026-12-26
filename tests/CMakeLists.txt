cmake_minimum_required(VERSION 3.20)
project(TabDisplayTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(protocol_tests protocol_tests.cpp)
target_include_directories(protocol_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../protocol)

add_executable(auth_unit_tests
    auth_e2e_tests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/trust_store.cpp
)
target_include_directories(auth_unit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../protocol
    ${CMAKE_CURRENT_SOURCE_DIR}/../host
)
target_link_libraries(auth_unit_tests PRIVATE crypt32 bcrypt)

add_executable(session_integration_tests
    session_integration_tests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/trust_store.cpp
)
target_include_directories(session_integration_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../protocol
    ${CMAKE_CURRENT_SOURCE_DIR}/../host
)
target_link_libraries(session_integration_tests PRIVATE ws2_32 crypt32 bcrypt)

add_executable(driver_broker_tests
    driver_broker_tests.cpp
    ../host/amyuni_display.cpp
    ../host/window_capture.cpp
    ../host/dxgi_capture.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/driver_broker.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/display_topology.cpp
)
target_include_directories(driver_broker_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../protocol
    ${CMAKE_CURRENT_SOURCE_DIR}/../host
    ${CMAKE_CURRENT_SOURCE_DIR}/../driver
)
target_link_libraries(driver_broker_tests PRIVATE setupapi d3d11 dxgi cfgmgr32 dwmapi)
target_compile_definitions(driver_broker_tests PRIVATE NOMINMAX UNICODE _UNICODE)

add_executable(pipe_tests
    pipe_tests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/named_pipe_server.cpp
)
target_include_directories(pipe_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../host
)
target_link_libraries(pipe_tests PRIVATE advapi32)
target_compile_definitions(pipe_tests PRIVATE
    DESKWING_ISOLATED_PIPE_TEST
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

enable_testing()
add_executable(driver_install_tests driver_install_tests.cpp)
add_test(NAME DriverInstallTests COMMAND driver_install_tests)
add_test(NAME ProtocolTests COMMAND protocol_tests)
add_test(NAME AuthUnitTests COMMAND auth_unit_tests)
add_test(NAME SessionIntegrationTests COMMAND session_integration_tests)
add_test(NAME DriverBrokerTests COMMAND driver_broker_tests)
add_test(NAME PipeTests COMMAND pipe_tests)

set_tests_properties(
    ProtocolTests
    AuthUnitTests
    SessionIntegrationTests
    DriverBrokerTests
    PipeTests
    PROPERTIES TIMEOUT 30
)
