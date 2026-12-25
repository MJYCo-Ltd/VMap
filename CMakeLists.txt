cmake_minimum_required(VERSION 3.22)
project(VMap LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

if(MSVC)
    add_compile_options(/utf-8 /MP /wd4100 /bigobj)
    add_compile_definitions(NOMINMAX NOGDI)
endif()

set(VMAP_VCPKG_ROOT "E:/Code/Git/OpenSouce/vcpkg" CACHE PATH "vcpkg root")
if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${VMAP_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "vcpkg toolchain")
endif()
set(VMAP_VSGCS_ROOT "E:/Code/Git/OpenSouce/vsgCs/install" CACHE PATH "vsgCs install prefix")
set(VMAP_VERSIONMATH_ROOT "E:/Code/Git/MJY/VersionMath" CACHE PATH "VersionMath root")
set(VMAP_QT_ROOT "D:/MyInstall/Qt/6.11.1/msvc2022_64" CACHE PATH "Qt prefix")

list(APPEND CMAKE_PREFIX_PATH
    "${VMAP_QT_ROOT}"
    "${VMAP_VCPKG_ROOT}/installed/x64-windows"
    "${VMAP_VSGCS_ROOT}")

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Qml Quick)
find_package(vsg REQUIRED)
find_package(vsgXchange REQUIRED)
find_package(asmjit CONFIG REQUIRED)
find_package(cesium-native REQUIRED)
find_package(vsgImGui CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(Microsoft.GSL CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(PROJ CONFIG REQUIRED)
find_package(tinyxml2 CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(vsgCs REQUIRED)
find_package(Vulkan REQUIRED)

add_subdirectory(VsgExtern)
add_subdirectory(SceneCore)
add_subdirectory(ExternShape)
add_subdirectory(LoadMap)
add_subdirectory(LoadQmlMap)

# Compile against the same public interface as an application, without linking
# the check into either example or adding private renderer include paths.
add_library(VMapPublicApiCheck OBJECT tests/PublicApi.cpp)
set_target_properties(VMapPublicApiCheck PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_link_libraries(VMapPublicApiCheck PRIVATE SceneCore)
add_dependencies(LoadMap VMapPublicApiCheck)
add_dependencies(LoadQmlMap VMapPublicApiCheck)

# Optional, deterministic GPU regression. The examples never depend on this target.
add_executable(VMapEarthLighting EXCLUDE_FROM_ALL
    tests/EarthLighting.cpp
    tests/EarthLightingFixture.cpp
    tests/EarthLightingMetrics.cpp
    tests/EarthLightingModelChecks.cpp
    tests/EarthLightingEarthChecks.cpp
)
target_link_libraries(VMapEarthLighting PRIVATE SceneCore)

# Exercise the private decoder and material ownership without exposing renderer types to clients.
add_executable(VMapModelSupport EXCLUDE_FROM_ALL tests/ModelSupport.cpp SceneCore/ModelIbl.cpp)
target_include_directories(VMapModelSupport PRIVATE SceneCore)
target_link_libraries(VMapModelSupport PRIVATE Qt6::Core vsg::vsg)
set_target_properties(VMapEarthLighting VMapModelSupport PROPERTIES
    AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/Bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/Bin"
    DEBUG_POSTFIX d)
