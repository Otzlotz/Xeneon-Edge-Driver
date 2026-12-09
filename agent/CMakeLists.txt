cmake_minimum_required(VERSION 3.22)
project(edgeline-agent VERSION 0.7.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# Headless: Qt Core for the event loop and settings, Network for the local
# socket the agent serves. No Widgets, no Gui, no DBus, no X11.
find_package(Qt6 REQUIRED COMPONENTS Core Network)
find_package(PkgConfig REQUIRED)

# Strict warnings for our own code (kept warning-clean; not applied to Qt moc).
add_compile_options(-Wall -Wextra -Wpedantic)

# Single source of truth for the version. Overridable so a packager can stamp a
# build.
set(EDGELINE_VERSION_STRING "${PROJECT_VERSION}" CACHE STRING
    "Version string this build reports")
add_compile_definitions(EDGELINE_VERSION="${EDGELINE_VERSION_STRING}")

pkg_check_modules(HIDAPI REQUIRED IMPORTED_TARGET hidapi-hidraw)

# --- proto: pure protocol framing, no deps, unit-testable ---
add_library(edgeline_proto STATIC
    src/proto/BragiFrame.cpp
)
target_include_directories(edgeline_proto PUBLIC src)

# --- pure logic: no Qt, no processes. ---
add_library(edgeline_logic STATIC
    src/core/DdcCapabilities.cpp
)
target_include_directories(edgeline_logic PUBLIC src)

# --- transport: hidapi-hidraw only ---
add_library(edgeline_transport STATIC
    src/transport/HidEnumerator.cpp
    src/transport/HidRecon.cpp
    src/transport/HidTransport.cpp
)
target_link_libraries(edgeline_transport PUBLIC edgeline_proto PkgConfig::HIDAPI)

# --- core: device logic behind a Qt event loop ---
add_library(edgeline_core STATIC
    src/core/AppSettings.cpp
    src/core/DdcClient.cpp
    src/core/EdgeDevice.cpp
    src/core/Profiles.cpp
    src/core/WriteGate.cpp
    src/ipc/RpcClient.cpp
    src/ipc/RpcServer.cpp
)
target_link_libraries(edgeline_core
    PUBLIC edgeline_transport edgeline_logic Qt6::Core Qt6::Network)

# --- the headless agent: owns every device, speaks JSON on a socket ---
add_executable(edgeline-agent
    src/agent/main.cpp
    src/agent/Api.cpp
)
target_link_libraries(edgeline-agent PRIVATE edgeline_core)

# --- the CLI ---
add_executable(edgeline src/cli/main.cpp)
target_link_libraries(edgeline PRIVATE edgeline_core)

# --- tests ---
enable_testing()

add_executable(edgeline_proto_tests tests/test_proto.cpp)
target_link_libraries(edgeline_proto_tests PRIVATE edgeline_proto)
target_include_directories(edgeline_proto_tests PRIVATE tests)
add_test(NAME proto COMMAND edgeline_proto_tests)

add_executable(edgeline_ddcclient_tests tests/test_ddcclient.cpp)
target_link_libraries(edgeline_ddcclient_tests PRIVATE edgeline_core)
target_include_directories(edgeline_ddcclient_tests PRIVATE tests)
# Runs DdcClient against a stand-in ddcutil that answers the way the Edge does.
add_test(NAME ddcclient
         COMMAND edgeline_ddcclient_tests
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fake-ddcutil)

add_executable(edgeline_capabilities_tests tests/test_capabilities.cpp)
target_link_libraries(edgeline_capabilities_tests PRIVATE edgeline_logic)
target_include_directories(edgeline_capabilities_tests PRIVATE tests)
# Reads a capability string captured from the real panel.
add_test(NAME capabilities
         COMMAND edgeline_capabilities_tests
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/xeneon-edge-capabilities.txt)

add_executable(edgeline_cli_tests tests/test_cli.cpp)
target_link_libraries(edgeline_cli_tests PRIVATE edgeline_core)
target_include_directories(edgeline_cli_tests PRIVATE tests)
# Runs the real CLI binary against an in-process RpcServer on a temp socket.
add_test(NAME cli COMMAND edgeline_cli_tests $<TARGET_FILE:edgeline>)
