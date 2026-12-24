cmake_minimum_required(VERSION 3.22)

# What the agent and the GUI show. "dev" for local builds; CI passes the release tag.
set(CHRONICLE_VERSION "dev" CACHE STRING "Version of the agent and GUI")
# Bundle metadata needs numbers: 2.1.0-rc1 gives 2.1.0, and dev gives 0.0.0.
string(REGEX MATCH "^[0-9]+(\\.[0-9]+)*" chronicle_numeric_version "${CHRONICLE_VERSION}")
if(NOT chronicle_numeric_version)
    set(chronicle_numeric_version "0.0.0")
endif()
project(chronicle VERSION ${chronicle_numeric_version} LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Oldest supported macOS")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Network WebSockets Widgets)
include(GNUInstallDirs)

add_library(chronicle-core STATIC
    core/config.cpp core/logging.cpp core/model.cpp core/runner.cpp core/service.cpp
    core/trackers.cpp core/transport.cpp
    core/platform/factory.cpp
    core/platform/gpu/level_zero.cpp core/platform/gpu/nvml.cpp
    # Reads only files, so it is built and tested everywhere.
    core/platform/linux/linux_collector.cpp
)
target_include_directories(chronicle-core PUBLIC core)
target_include_directories(chronicle-core SYSTEM PRIVATE third_party/level-zero)
target_link_libraries(chronicle-core PUBLIC Qt6::Core Qt6::Network Qt6::WebSockets)
target_compile_definitions(chronicle-core PUBLIC CHRONICLE_VERSION="${CHRONICLE_VERSION}")
if(MSVC)
    target_compile_options(chronicle-core PRIVATE /W3 /utf-8)
else()
    target_compile_options(chronicle-core PRIVATE -Wall -Wextra)
endif()

if(APPLE)
    target_sources(chronicle-core PRIVATE core/platform/macos/macos_collector.cpp)
    target_link_libraries(chronicle-core PUBLIC "-framework IOKit" "-framework CoreFoundation")
elseif(WIN32)
    target_sources(chronicle-core PRIVATE core/platform/windows/windows_collector.cpp)
    target_link_libraries(chronicle-core PUBLIC dxgi iphlpapi pdh powrprof psapi)
    target_compile_definitions(chronicle-core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

add_executable(chronicle-agent agent/main.cpp)
target_link_libraries(chronicle-agent PRIVATE chronicle-core)

add_executable(chronicle-gui gui/main.cpp gui/mainwindow.cpp)
target_link_libraries(chronicle-gui PRIVATE chronicle-core Qt6::Widgets)

if(WIN32)
    # The icon of the program file: Start menu, taskbar and Explorer.
    target_sources(chronicle-gui PRIVATE gui/chronicle.rc)
    set_target_properties(chronicle-agent chronicle-gui PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(APPLE)
    # One bundle holds both programs, so the agent shares the bundled Qt.
    set_target_properties(chronicle-gui PROPERTIES
        MACOSX_BUNDLE TRUE
        OUTPUT_NAME "Device Chronicle"
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.pyprism.chronicle
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    # Both programs load Qt from the bundle. Do not rely on macdeployqt to add this.
    set_target_properties(chronicle-gui chronicle-agent PROPERTIES
        INSTALL_RPATH "@executable_path/../Frameworks")
    install(TARGETS chronicle-gui BUNDLE DESTINATION .)
    install(TARGETS chronicle-agent RUNTIME DESTINATION "Device Chronicle.app/Contents/MacOS")
else()
    if(UNIX)
        # Find the deployed Qt next to the programs, not the build machine's.
        set_target_properties(chronicle-gui chronicle-agent PROPERTIES
            INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    endif()
    install(TARGETS chronicle-gui chronicle-agent RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    # Copies the Qt libraries and plugins next to the programs.
    qt_generate_deploy_app_script(TARGET chronicle-gui OUTPUT_SCRIPT deploy_script
        NO_UNSUPPORTED_PLATFORM_ERROR)
    install(SCRIPT ${deploy_script})
    if(WIN32)
        # The Visual C++ runtime, for machines that do not have it.
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ${CMAKE_INSTALL_BINDIR})
        include(InstallRequiredSystemLibraries)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
