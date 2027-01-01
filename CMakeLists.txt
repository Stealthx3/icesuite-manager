# IceSuite manager: a Qt 6 / QML app for Windows that installs, updates and removes IceSuite apps from a channel's
# feed. Two layers: the C++ core (src/core) and the QML interface (src/app).
cmake_minimum_required(VERSION 3.21)
project(IceSuiteManager VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Network Qml Quick QuickControls2 Test)
qt_standard_project_setup(REQUIRES 6.8)

add_subdirectory(src/core)
if(WIN32)
    add_subdirectory(src/app)      # it installs and removes, which only the Windows part of the core does
endif()

enable_testing()
add_subdirectory(tests)
