# SOLVFX panel preview: renders sample properties panels with the real stylesheet, design tokens, shared painting
# code and bundled font, without a screen (QT_QPA_PLATFORM=offscreen). Development tool, not shipped.
cmake_minimum_required(VERSION 3.10)
project(solvfx_panelpreview CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt5 REQUIRED COMPONENTS Widgets)
add_executable(panelpreview main.cpp)
target_include_directories(panelpreview PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../Gui)
target_link_libraries(panelpreview Qt5::Widgets)
