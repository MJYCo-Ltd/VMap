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
set(VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR "" CACHE PATH "Optional VersionMath Inc tree for terrain and hydrology headers")
if(NOT VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR)
    set(VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR "${VMAP_VERSIONMATH_ROOT}/Inc")
endif()
foreach(header IN ITEMS GisMath/TerrainGrid.h Math/TriangleMesh.h Math/SimplePolygon.h
                        Math/CompensatedSum.h Hydrology/Volumes.h)
    if(NOT EXISTS "${VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR}/${header}")
        message(FATAL_ERROR "Missing VersionMath ${header}. Use the matching VersionMath revision or set VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR to its Inc directory.")
    endif()
endforeach()
set(VMAP_QT_ROOT "D:/MyInstall/Qt/6.11.1/msvc2022_64" CACHE PATH "Qt prefix")

list(APPEND CMAKE_PREFIX_PATH
    "${VMAP_QT_ROOT}"
    "${VMAP_VCPKG_ROOT}/installed/x64-windows"
    "${VMAP_VSGCS_ROOT}")

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Qml Quick Network)
find_package(ZLIB REQUIRED)
find_package(hdf5 CONFIG QUIET)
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

# Shared target conventions. Build-time tools such as VMapIblBake stay in the build tree.
function(vmap_disable_autogen target)
    set_target_properties(${target} PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
endfunction()

function(vmap_output target)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/Bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/Bin"
        ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/Lib"
        ARCHIVE_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/Lib"
        LIBRARY_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/Lib"
        LIBRARY_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/Lib"
        DEBUG_POSTFIX d)
endfunction()

function(vmap_add_check target)
    cmake_parse_arguments(CHECK "" "" "SOURCES;LIBRARIES;INCLUDES" ${ARGN})
    add_executable(${target} EXCLUDE_FROM_ALL ${CHECK_SOURCES})
    vmap_output(${target})
    vmap_disable_autogen(${target})
    if(CHECK_INCLUDES)
        target_include_directories(${target} PRIVATE ${CHECK_INCLUDES})
    endif()
    target_link_libraries(${target} PRIVATE ${CHECK_LIBRARIES})
endfunction()

# One producer for the files both examples use. Keep the QML import scan per target.
set(vmap_bin "${PROJECT_SOURCE_DIR}/Bin")
set(vmap_vcpkg_bin "${VMAP_VCPKG_ROOT}/installed/x64-windows/bin")
set(vmap_cs_share "${VMAP_VSGCS_ROOT}/share/vsgCs")
file(GLOB_RECURSE runtime_files CONFIGURE_DEPENDS "${vmap_vcpkg_bin}/*" "${vmap_cs_share}/*")
set(math_dlls "${VMAP_VERSIONMATH_ROOT}/Lib/Math.dll"
              "${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.dll"
              "${VMAP_VERSIONMATH_ROOT}/Lib/Satellite.dll")
set(runtime_stamp "${CMAKE_CURRENT_BINARY_DIR}/vmap-runtime.stamp")
add_custom_command(OUTPUT "${runtime_stamp}"
    BYPRODUCTS "${vmap_bin}/Math.dll" "${vmap_bin}/GisMath.dll" "${vmap_bin}/Satellite.dll"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${vmap_bin}/Data/Earth/earth-image"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${vmap_cs_share}" "${vmap_bin}/share/vsgCs"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${vmap_vcpkg_bin}" "${vmap_bin}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${math_dlls} "${vmap_bin}"
    COMMAND ${CMAKE_COMMAND} -E touch "${runtime_stamp}"
    DEPENDS ${math_dlls} ${runtime_files} "${CMAKE_CURRENT_LIST_FILE}"
    VERBATIM)
add_custom_target(VMapExampleRuntime DEPENDS "${runtime_stamp}")

function(vmap_example target)
    vmap_output(${target})
    add_dependencies(${target} VMapExampleRuntime VMapPublicApiCheck)
    set(deploy_args --no-translations)
    if(ARGC GREATER 1)
        set(qml "${CMAKE_CURRENT_SOURCE_DIR}/${ARGV1}")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${qml}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${qml}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
        list(APPEND deploy_args --qmldir "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${VMAP_QT_ROOT}/bin/windeployqt.exe" ${deploy_args} "$<TARGET_FILE:${target}>"
        VERBATIM)
endfunction()

add_subdirectory(VsgExtern)
add_subdirectory(SceneCore)
add_subdirectory(ExternShape)

# The public API check never receives private include directories.
add_library(VMapPublicApiCheck OBJECT tests/PublicApi.cpp)
vmap_disable_autogen(VMapPublicApiCheck)
target_link_libraries(VMapPublicApiCheck PRIVATE SceneCore)
add_subdirectory(LoadMap)
add_subdirectory(LoadQmlMap)

# These regression executables remain opt-in, independent of the examples.
vmap_add_check(VMapEarthLighting
    SOURCES tests/EarthLighting.cpp tests/EarthLightingFixture.cpp tests/EarthLightingMetrics.cpp
            tests/EarthLightingModelChecks.cpp tests/EarthLightingEarthChecks.cpp
            tests/EarthLightingCamera.cpp tests/EarthLightingSky.cpp
    LIBRARIES SceneCore ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib)
vmap_add_check(VMapModelSupport
    SOURCES tests/ModelSupport.cpp SceneCore/ModelIbl.cpp SceneCore/ModelLoader.cpp
    INCLUDES SceneCore
    LIBRARIES Qt6::Gui vsg::vsg)
vmap_add_check(VMapGfsCheck
    SOURCES tests/GfsCheck.cpp SceneCore/NoaaGfs.cpp
    INCLUDES SceneCore
    LIBRARIES Qt6::Core)
vmap_add_check(VMapTiandituCheck
    SOURCES tests/TiandituCheck.cpp SceneCore/TiandituTiles.cpp SceneCore/TiandituGround.cpp
    INCLUDES SceneCore ${VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR}
    LIBRARIES Qt6::Core Qt6::Gui Qt6::Network ZLIB::ZLIB)
vmap_add_check(VMapTerrainMathCheck
    SOURCES tests/TerrainMathCheck.cpp
    INCLUDES SceneCore ${VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR}
    LIBRARIES vsg::vsg)
vmap_add_check(VMapProjectTerrainCheck
    SOURCES tests/ProjectTerrainCheck.cpp
    LIBRARIES SceneCore)
vmap_add_check(VMapHostInputCheck
    SOURCES tests/HostInputCheck.cpp
    INCLUDES SceneCore Private
    LIBRARIES SceneCore vsg::vsg ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib $<$<PLATFORM_ID:Windows>:user32>)
if(WIN32)
    # The check compiles the capture implementation with local Win32 test wrappers.
    set_property(SOURCE tests/WinCaptureCheck.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/SceneCore/WinCapture.cpp")
    vmap_add_check(VMapWinCaptureCheck
        SOURCES tests/WinCaptureCheck.cpp
        INCLUDES SceneCore
        LIBRARIES user32 gdi32)
    vmap_add_check(VMapHostOleCheck
        SOURCES tests/HostOleCheck.cpp
        LIBRARIES SceneCore ole32 user32)
endif()
vmap_add_check(VMapSceneTreeCheck
    SOURCES tests/SceneTreeCheck.cpp
    INCLUDES Private
    LIBRARIES SceneCore)
vmap_add_check(VMapWorldCheck
    SOURCES tests/MapWorldCheck.cpp
    LIBRARIES SceneCore)
vmap_add_check(VMapMultiSceneCheck
    SOURCES tests/MultiSceneCheck.cpp
    INCLUDES Private
    LIBRARIES SceneCore vsg::vsg)
vmap_add_check(VMapShapeCheck
    SOURCES tests/ShapeCheck.cpp
    INCLUDES Private
    LIBRARIES ExternShape)
vmap_add_check(VMapRenderDataCheck
    SOURCES tests/RenderDataCheck.cpp
    INCLUDES SceneCore Private Inc ${VMAP_VERSIONMATH_ROOT}/Inc ${VMAP_VERSIONMATH_ROOT}/Inc/Math
    LIBRARIES Qt6::Gui vsg::vsg ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib ${VMAP_VERSIONMATH_ROOT}/Lib/Satellite.lib)
