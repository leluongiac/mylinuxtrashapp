cmake_minimum_required(VERSION 3.16)
project(pockube VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

option(ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(ENABLE_WERROR "Treat compiler warnings as errors" OFF)

add_compile_options(-Wall -Wextra)
if(ENABLE_WERROR)
    add_compile_options(-Werror)
endif()
if(ENABLE_SANITIZERS)
    add_compile_options(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

set(OpenGL_GL_PREFERENCE GLVND)
find_package(OpenGL REQUIRED)
find_package(glfw3 QUIET)
if(NOT glfw3_FOUND)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GLFW3 REQUIRED IMPORTED_TARGET glfw3)
endif()

add_executable(pockube
    src/main.cpp
    src/cube.cpp
    src/solver.cpp
    src/renderer.cpp
    src/gl_loader.cpp
)

target_link_libraries(pockube PRIVATE OpenGL::GL)
if(TARGET glfw)
    target_link_libraries(pockube PRIVATE glfw)
else()
    target_link_libraries(pockube PRIVATE PkgConfig::GLFW3)
endif()

install(TARGETS pockube RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/pockube.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/pockube.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/${PROJECT_NAME})

enable_testing()
add_executable(test_pockube
    tests/test_pockube.cpp
    src/cube.cpp
    src/solver.cpp
)
target_include_directories(test_pockube PRIVATE src)
add_test(NAME rubik_unit_tests COMMAND test_pockube)
