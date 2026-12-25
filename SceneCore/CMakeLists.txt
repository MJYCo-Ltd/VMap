add_library(SceneCore SHARED
    SceneCore.cpp
    SceneGraphManager.cpp
    QtSceneGraph.cpp
    QtWindow.cpp
    QtViewPort.cpp
    QtRender.cpp
    WinCapture.cpp
    MapControl.cpp
    MapRenderer.cpp
    MapImpl.cpp
    PlotNodes.cpp
    HudNodes.cpp
    Tool.cpp
    ResourceLod.cpp
    SpaceEnv.cpp
    StarCatalog.cpp
    TerrainHeight.cpp
    VisualDepth.cpp
    SatelliteNodes.cpp
    SceneGroupImpl.cpp
    ExtraNodes.cpp
    SceneGroups.cpp
    NodeAbilityStore.cpp
    QtOsgItem.cpp
    ${CMAKE_SOURCE_DIR}/Inc/Qml/QtOsgItem.h
    GeoMath.cpp
)

target_include_directories(SceneCore
    PUBLIC
        ${CMAKE_SOURCE_DIR}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc/Math
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${VMAP_VSGCS_ROOT}/include
)

target_compile_definitions(SceneCore PRIVATE SCENECORE_LIBRARY OSGEXTERN_LIBRARY)

target_link_libraries(SceneCore
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Qml
        Qt6::Quick
    PRIVATE
        VsgExtern
        vsg::vsg
        vsgXchange::vsgXchange
        vsgCs
        CsApp
        Vulkan::Vulkan
        gdi32
        user32
        ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib
        ${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.lib
        ${VMAP_VERSIONMATH_ROOT}/Lib/Satellite.lib
)

set_target_properties(SceneCore PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Bin
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Bin
    LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Lib
    LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Lib
    ARCHIVE_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Lib
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Lib
    OUTPUT_NAME SceneCore
    DEBUG_POSTFIX d
)
