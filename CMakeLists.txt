cmake_minimum_required(VERSION 3.22.1)
project(libshot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Path to Dear ImGui (automatically cloned by GitHub Actions into ./imgui)
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imgui")

set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)

add_library(shot SHARED
    main.cpp
    ${IMGUI_SOURCES}
)

target_include_directories(shot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)

target_compile_definitions(shot PRIVATE
    IMGUI_IMPL_OPENGL_ES3
)

target_compile_options(shot PRIVATE
    -O2
    -fvisibility=hidden
    -Wall
    -Wno-unused-function
)

target_link_libraries(shot PRIVATE
    EGL
    GLESv3
    log
    dl
    m
)
