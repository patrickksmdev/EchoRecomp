cmake_minimum_required(VERSION 3.22)
project(echo_recomp C CXX)

execute_process(
    COMMAND git describe --tags --abbrev=0
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE ECHO_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT ECHO_VERSION)
    set(ECHO_VERSION "dev")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(VULKAN REQUIRED vulkan)
pkg_check_modules(FFMPEG REQUIRED libavcodec libavutil libswscale)
pkg_check_modules(LUAJIT luajit)

add_subdirectory(runtime/recompiler)

file(GLOB GENERATED_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/generated/*.c")

if(GENERATED_SOURCES)
    add_library(echo_game SHARED
        ${GENERATED_SOURCES}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/gamelib_entry.c"
    )
    target_include_directories(echo_game PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
    )
    target_compile_options(echo_game PRIVATE
        -O2
        -fPIC
        -Wno-unused-variable
        -Wno-unused-label
        -Wno-parentheses
        -Wno-shift-count-overflow
        -Wno-unused-function
        -Wno-unused-but-set-variable
    )
    set_target_properties(echo_game PROPERTIES
        OUTPUT_NAME "echo_game"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_link_options(echo_game PRIVATE -Wl,--allow-shlib-undefined)
endif()

file(GLOB NVN_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/nnsdk/nvn/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/nnsdk/nvn/lsfg/*.cpp"
)

set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
set(IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp"
)

add_executable(echo_recomp
    runtime/src/main.c
    runtime/src/loader.c
    runtime/src/dispatch.c
    runtime/src/gamelib.c
    runtime/src/launcher.cpp
    runtime/src/hle_libc.c
    runtime/src/hle_nn_os.c
    runtime/src/hle_nn_fs.c
    runtime/src/hle_nn_vi.c
    runtime/src/hle_nn_hid.c
    runtime/src/hle_movie.c
    runtime/src/niagara_vm.c
    runtime/src/ue4ss_mini.c
    runtime/src/nnsdk_compat.cpp
    ${IMGUI_SOURCES}
    ${NVN_SOURCES}
)
set_target_properties(echo_recomp PROPERTIES ENABLE_EXPORTS TRUE)
target_include_directories(echo_recomp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${SDL2_INCLUDE_DIRS}
    ${VULKAN_INCLUDE_DIRS}
    ${FFMPEG_INCLUDE_DIRS}
)
target_compile_definitions(echo_recomp PRIVATE ECHO_VERSION="${ECHO_VERSION}")
target_link_libraries(echo_recomp PRIVATE
    eden_shader
    Threads::Threads
    ${SDL2_LIBRARIES}
    ${VULKAN_LIBRARIES}
    ${FFMPEG_LIBRARIES}
    m
    dl
)
if(LUAJIT_FOUND)
    target_compile_definitions(echo_recomp PRIVATE ECHO_HAVE_LUAJIT=1)
    target_include_directories(echo_recomp PRIVATE ${LUAJIT_INCLUDE_DIRS})
    target_link_libraries(echo_recomp PRIVATE ${LUAJIT_LIBRARIES})
endif()
