# Windows production callers link the Go runtime/transport into the executable.
set(KANADE_TRANSPORT_DIR "$ENV{KANADE_TRANSPORT_DIR}" CACHE PATH
    "Directory containing the Windows x64 Kanade C archive and ABI header")
if (NOT MINGW OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
    NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64|x64)$")
    message(FATAL_ERROR "Kanade transport requires a Windows x64 MinGW toolchain")
endif ()
if (NOT KANADE_TRANSPORT_DIR OR
    NOT EXISTS "${KANADE_TRANSPORT_DIR}/libkanade_transport.a" OR
    IS_DIRECTORY "${KANADE_TRANSPORT_DIR}/libkanade_transport.a" OR
    NOT EXISTS "${KANADE_TRANSPORT_DIR}/kanade_transport.h" OR
    IS_DIRECTORY "${KANADE_TRANSPORT_DIR}/kanade_transport.h")
    message(FATAL_ERROR "Set KANADE_TRANSPORT_DIR to the directory containing libkanade_transport.a and kanade_transport.h")
endif ()
add_library(Kanade::Transport STATIC IMPORTED GLOBAL)
set_target_properties(Kanade::Transport PROPERTIES
    IMPORTED_LOCATION "${KANADE_TRANSPORT_DIR}/libkanade_transport.a"
    INTERFACE_INCLUDE_DIRECTORIES "${KANADE_TRANSPORT_DIR}"
    INTERFACE_LINK_LIBRARIES "ntdll;ws2_32;winmm;bcrypt;iphlpapi;crypt32;advapi32;userenv")
