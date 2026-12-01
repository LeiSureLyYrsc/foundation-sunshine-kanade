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
    if(TARGET Kanade::Transport)
        install(DIRECTORY "${KANADE_TRANSPORT_DIR}/licenses/" DESTINATION "licenses/kanade-transport" COMPONENT application)
        install(FILES "${KANADE_TRANSPORT_DIR}/kanade-transport-build.json" DESTINATION "." COMPONENT application)
    endif()
    option(SUNSHINE_PACKAGE_GUI_AGENT "Package the optional full desktop Panel and its user-session tray agent." OFF)
    if(SUNSHINE_ENABLE_GUI_AGENT AND NOT SUNSHINE_PACKAGE_GUI_AGENT)
        message(FATAL_ERROR "SUNSHINE_ENABLE_GUI_AGENT=ON requires SUNSHINE_PACKAGE_GUI_AGENT=ON so the selected tray agent is packaged.")
    endif()

    if(NOT SUNSHINE_PACKAGE_GUI_AGENT)
        message(STATUS "Full desktop Panel packaging disabled; Core tray is self-contained")
    else()
        include(${CMAKE_MODULE_PATH}/packaging/ValidatePairedGUI.cmake)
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
