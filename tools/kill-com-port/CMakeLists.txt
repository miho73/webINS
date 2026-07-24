cmake_minimum_required(VERSION 3.20)
project(kill_com_port LANGUAGES CXX)

# The .manifest source is embedded by MSVC's manifest tool → requireAdministrator.
add_executable(kill-com-port kill-com-port.cpp kill-com-port.manifest)

set_target_properties(kill-com-port PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "kill-com-port")

target_compile_definitions(kill-com-port PRIVATE UNICODE _UNICODE)
target_link_libraries(kill-com-port PRIVATE advapi32 setupapi shell32)

if(MSVC)
    # Static CRT → no VC++ redistributable needed on the target machine.
    set_property(TARGET kill-com-port PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # Let the embedded kill-com-port.manifest supply the UAC level instead of the
    # linker's default asInvoker.
    target_link_options(kill-com-port PRIVATE /MANIFESTUAC:NO)
endif()

# Usage:
#   cmake -B build -A x64
#   cmake --build build --config Release
