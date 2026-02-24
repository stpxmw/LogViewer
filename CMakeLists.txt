cmake_minimum_required(VERSION 4.0)
project(LogViewer)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

set(CMAKE_PREFIX_PATH "/opt/homebrew/opt/qt@5")
find_package(Qt5 COMPONENTS
        Core
        Gui
        Widgets
        REQUIRED)

add_executable(LogViewer main.cpp
        h/LogViewer.h
        src/LogViewer.cpp)
target_link_libraries(LogViewer
        Qt5::Core
        Qt5::Gui
        Qt5::Widgets
)

