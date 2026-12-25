add_library(SceneCore SHARED
    SceneCore.cpp
    SceneGraphManager.cpp
    QtSceneGraph.cpp
    QtWindow.cpp
    QtViewPort.cpp
    QtRender.cpp
    HdrPass.cpp
    ProbeScene.cpp
    ProbeSceneCollect.cpp
    ProbeSceneRays.cpp
    ReflectionProbe.cpp
    WinCapture.cpp
    MapControl.cpp
    MapRenderer.cpp
    MapRendererLighting.cpp
    MapRendererMaterials.cpp
    MapRendererWorld.cpp
    MapRendererGeometry.cpp
    MapRendererVisibility.cpp
    MapRendererPlots.cpp
    MapRendererModels.cpp
    MapRendererSky.cpp
    MapRendererHud.cpp
    ModelEnvironment.cpp
    ModelIbl.cpp
    EarthSurface.cpp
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

# Bake scene-linear radiance, diffuse irradiance and the split-sum integral on the build host.
# The renderer only uploads the resulting floating-point textures when a model is present.
add_executable(VMapIblBake EXCLUDE_FROM_ALL IblBake.cpp)
set_target_properties(VMapIblBake PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
set(ibl_texture "${CMAKE_CURRENT_BINARY_DIR}/ibl.bin")
add_custom_command(OUTPUT "${ibl_texture}"
    COMMAND VMapIblBake "${ibl_texture}"
    DEPENDS VMapIblBake
    VERBATIM)
set_source_files_properties("${ibl_texture}" PROPERTIES GENERATED TRUE QT_RESOURCE_ALIAS "ibl.bin")
qt_add_resources(SceneCore vmap_ibl
    PREFIX "/vmap"
    FILES "${ibl_texture}"
    OPTIONS -no-compress)

# NASA Earth Observatory, Black Marble 2016 grayscale, global 0.1 degree grid.
# Keep the original JPEG inside SceneCore so both clients work offline.
qt_add_resources(SceneCore vmap_earth
    PREFIX "/vmap"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/data"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/data/BlackMarble_2016_01deg_gray.jpg"
    OPTIONS -no-compress)

# Compile the HDR composite at build time and embed it in SceneCore.
if(NOT TARGET Vulkan::glslangValidator)
    message(FATAL_ERROR "SceneCore requires glslangValidator from the Vulkan SDK")
endif()
set(composite_parts
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeAtmosphere.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeOcean.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeGeometry.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeProbe.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeLighting.glsl")
foreach(stage IN ITEMS Vert Frag)
    string(TOLOWER "${stage}" extension)
    set(shader "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthComposite.${extension}")
    set(shader_dependencies "${shader}")
    if(stage STREQUAL "Frag")
        list(APPEND shader_dependencies ${composite_parts})
    endif()
    set(header "${CMAKE_CURRENT_BINARY_DIR}/EarthComposite${stage}.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND Vulkan::glslangValidator -V --target-env vulkan1.1
                --vn "EarthComposite${stage}" -o "${header}" "${shader}"
        DEPENDS ${shader_dependencies}
        VERBATIM)
    set_source_files_properties("${header}" PROPERTIES SKIP_AUTOGEN ON)
    target_sources(SceneCore PRIVATE "${header}")
endforeach()
set_property(SOURCE HdrPass.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")

target_include_directories(SceneCore
    PUBLIC
        ${CMAKE_SOURCE_DIR}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc/Math
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/Private
        ${CMAKE_SOURCE_DIR}/VsgExtern
        ${VMAP_VSGCS_ROOT}/include
)

target_compile_definitions(SceneCore PRIVATE SCENECORE_LIBRARY)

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
