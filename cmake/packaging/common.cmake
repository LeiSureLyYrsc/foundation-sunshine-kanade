# common packaging

# common cpack options
set(CPACK_PACKAGE_NAME ${CMAKE_PROJECT_NAME})
set(CPACK_PACKAGE_VENDOR "qiin2333")
string(REGEX REPLACE "^v" "" CPACK_PACKAGE_VERSION ${PROJECT_VERSION})  # remove the v prefix if it exists
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/cpack_artifacts)
set(CPACK_PACKAGE_CONTACT "https://alkaidlab.com")
set(CPACK_PACKAGE_DESCRIPTION ${CMAKE_PROJECT_DESCRIPTION})
set(CPACK_PACKAGE_HOMEPAGE_URL ${CMAKE_PROJECT_HOMEPAGE_URL})
set(CPACK_RESOURCE_FILE_LICENSE ${PROJECT_SOURCE_DIR}/LICENSE)
set(CPACK_PACKAGE_ICON ${PROJECT_SOURCE_DIR}/assets/brand/sunshine.png)
set(CPACK_PACKAGE_FILE_NAME "${CMAKE_PROJECT_NAME}")
set(CPACK_STRIP_FILES YES)

# The installer payload is cleaned in inno_staging by make-symbols.py. The portable ZIP is installed by CPack into its
# own staging tree, so clean that tree too, after CPack has copied the files and before the archive is written.
if(WIN32)
    if(Python3_EXECUTABLE)
        configure_file(
            "${CMAKE_MODULE_PATH}/packaging/strip-cpack-symbols.cmake.in"
            "${CMAKE_CURRENT_BINARY_DIR}/strip-cpack-symbols.cmake"
            @ONLY)
        set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_CURRENT_BINARY_DIR}/strip-cpack-symbols.cmake")
    else()
        message(WARNING "Python3_EXECUTABLE is not set: the portable ZIP may carry COFF symbols")
    endif()
endif()

# install common assets
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/common/assets/"
        DESTINATION "${SUNSHINE_ASSETS_DIR}"
        PATTERN "web" EXCLUDE)

# install ABR prompt template
install(FILES "${PROJECT_SOURCE_DIR}/src/assets/abr_prompt.md"
        DESTINATION "${SUNSHINE_ASSETS_DIR}")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/assets")
configure_file("${PROJECT_SOURCE_DIR}/src/assets/abr_prompt.md"
               "${CMAKE_CURRENT_BINARY_DIR}/assets/abr_prompt.md"
               COPYONLY)
include(${CMAKE_MODULE_PATH}/packaging/assets.cmake)

# install built vite assets
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/assets/web"
        DESTINATION "${SUNSHINE_ASSETS_DIR}")

# The full desktop Panel is optional; Core carries its own lightweight tray.
if(WIN32)
    option(SUNSHINE_PREFER_LOCAL_GUI "Prefer a locally-built Tauri GUI over the downloaded GUI binary" ON)
    option(SUNSHINE_PACKAGE_GUI_AGENT "Package the optional full desktop Panel and its user-session tray agent." OFF)
    if(SUNSHINE_ENABLE_GUI_AGENT AND NOT SUNSHINE_PACKAGE_GUI_AGENT)
        message(FATAL_ERROR "SUNSHINE_ENABLE_GUI_AGENT=ON requires SUNSHINE_PACKAGE_GUI_AGENT=ON so the selected tray agent is packaged.")
    endif()

    set(_local_gui_dir "")
    if(SUNSHINE_PACKAGE_GUI_AGENT AND SUNSHINE_PREFER_LOCAL_GUI)
        set(TAURI_TARGET_DIR "${SUNSHINE_SOURCE_ASSETS_DIR}/common/sunshine-control-panel/src-tauri/target")
        set(_candidate_gui_dirs
                "${TAURI_TARGET_DIR}/release"
                "${TAURI_TARGET_DIR}/x86_64-pc-windows-gnu/release"
                "${TAURI_TARGET_DIR}/x86_64-pc-windows-msvc/release")
        set(_local_gui_timestamp "")
        foreach(_candidate_gui_dir IN LISTS _candidate_gui_dirs)
            set(_candidate_gui_exe "${_candidate_gui_dir}/sunshine-gui.exe")
            set(_candidate_stylus_plugin "${_candidate_gui_dir}/alkaidlab-plugin-stylus.dll")
            if(EXISTS "${_candidate_gui_exe}" AND EXISTS "${_candidate_stylus_plugin}")
                file(SIZE "${_candidate_gui_exe}" _candidate_gui_size)
                file(SIZE "${_candidate_stylus_plugin}" _candidate_stylus_plugin_size)
                if(_candidate_gui_size GREATER 0 AND _candidate_stylus_plugin_size GREATER 0)
                    file(TIMESTAMP "${_candidate_gui_exe}" _candidate_gui_timestamp "%Y%m%d%H%M%S" UTC)
                    if(NOT _local_gui_dir OR _candidate_gui_timestamp STRGREATER _local_gui_timestamp)
                        set(_local_gui_dir "${_candidate_gui_dir}")
                        set(_local_gui_timestamp "${_candidate_gui_timestamp}")
                    endif()
                endif()
            endif()
        endforeach()
    endif()

    if(NOT SUNSHINE_PACKAGE_GUI_AGENT)
        message(STATUS "Full desktop Panel packaging disabled; Core tray is self-contained")
    elseif(_local_gui_dir)
        set(GUI_DIR "${_local_gui_dir}")
        set(GUI_DIR "${_local_gui_dir}" CACHE PATH "GUI binary directory" FORCE)
        message(STATUS "Using local Sunshine GUI binary at ${GUI_DIR}")
    else()
        include(${CMAKE_MODULE_PATH}/packaging/FetchGUI.cmake)
    endif()

    if(SUNSHINE_PACKAGE_GUI_AGENT AND EXISTS "${GUI_DIR}/sunshine-gui.exe" AND
       EXISTS "${GUI_DIR}/alkaidlab-plugin-stylus.dll")
        install(PROGRAMS "${GUI_DIR}/sunshine-gui.exe"
            DESTINATION "${SUNSHINE_ASSETS_DIR}/gui"
            COMPONENT gui)
        install(FILES "${GUI_DIR}/alkaidlab-plugin-stylus.dll"
            DESTINATION "${SUNSHINE_ASSETS_DIR}/gui"
            COMPONENT gui)
        # Paired production packages have the locked Panel checkout. Compile-only
        # jobs may omit that submodule; the final package verifies the license.
        install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/common/sunshine-control-panel/LICENSE"
            DESTINATION "licenses/foundation-panel" COMPONENT gui OPTIONAL)
        # Tauri may generate this file after CMake configure time. Register an
        # optional install rule now so clean local builds can still include it.
        install(FILES "${GUI_DIR}/WebView2Loader.dll"
            DESTINATION "${SUNSHINE_ASSETS_DIR}/gui"
            COMPONENT gui
            OPTIONAL)
    else()
        if(SUNSHINE_PACKAGE_GUI_AGENT)
            message(FATAL_ERROR "SUNSHINE_PACKAGE_GUI_AGENT=ON requires a complete Panel GUI bundle.")
        endif()
    endif()
endif()

# platform specific packaging
if(WIN32)
    include(${CMAKE_MODULE_PATH}/packaging/windows.cmake)
elseif(UNIX)
    include(${CMAKE_MODULE_PATH}/packaging/unix.cmake)

    if(APPLE)
        include(${CMAKE_MODULE_PATH}/packaging/macos.cmake)
    else()
        include(${CMAKE_MODULE_PATH}/packaging/linux.cmake)
    endif()
endif()

include(CPack)
