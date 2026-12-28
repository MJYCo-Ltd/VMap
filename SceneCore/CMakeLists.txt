add_library(SceneCore SHARED
    SceneCore.cpp
    CloudWeather.cpp
    NoaaGmgsi.cpp
    GfsForecast.cpp
    NoaaGfs.cpp
    TiandituTiles.cpp
    TiandituOverlay.cpp
    TiandituGround.cpp
    LocalTerrain.cpp
    SceneGraphManager.cpp
    QtSceneGraph.cpp
    QtWindow.cpp
    QtViewPort.cpp
    QtRender.cpp
    SceneRuntime.cpp
    GpuFrames.cpp
    GpuFrames.h
    HdrPass.cpp
    ProbeScene.cpp
    ProbeSceneCollect.cpp
    ProbeSceneRays.cpp
    ReflectionProbe.cpp
    WinCapture.cpp
    MapControl.cpp
    MapRenderer.cpp
    MapRendererCamera.cpp
    MapRendererLighting.cpp
    MapRendererMaterials.cpp
    MapRendererWorld.cpp
    MapRendererTerrain.cpp
    MapRendererGeometry.cpp
    MapRendererVisibility.cpp
    MapRendererPlots.cpp
    MapRendererModels.cpp
    ModelLoader.cpp
    MapRendererSky.cpp
    MapRendererHud.cpp
    ModelEnvironment.cpp
    ModelIbl.cpp
    EarthSurface.cpp
    MapImpl.cpp
    PlotNodes.cpp
    HudNodes.cpp
    Tool.cpp
    SpaceEnv.cpp
    StarCatalog.cpp
    TerrainHeight.cpp
    ProjectTerrain.cpp
    WaterVolumes.cpp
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
vmap_disable_autogen(VMapIblBake)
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
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EarthCompositeCommon.glsl"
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

# WaterVolumes.h exposes the header-only Hydrology result types to clients.
if(NOT VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR STREQUAL "${VMAP_VERSIONMATH_ROOT}/Inc")
    target_include_directories(SceneCore BEFORE INTERFACE "${VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR}")
    set_property(SOURCE ProjectTerrain.cpp WaterVolumes.cpp MapImpl.cpp MapRendererGeometry.cpp
        MapRendererWorld.cpp MapRendererTerrain.cpp EarthSurface.cpp TiandituGround.cpp
        APPEND PROPERTY INCLUDE_DIRECTORIES "${VMAP_VERSIONMATH_TERRAIN_INCLUDE_DIR}")
endif()

# The installed static library groups both process-global getters with member
# definitions we need. Compile those objects locally instead of fetching or
# editing vsgCs. Its remaining archive members resolve against the same ABI.
include(SceneVsgCs.cmake)

target_link_libraries(SceneCore
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Qml
        Qt6::Quick
    PRIVATE
        Qt6::Network
        ZLIB::ZLIB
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

vmap_output(SceneCore)

# Reuse the installed C API or the existing package artifacts.
if(TARGET hdf5::hdf5-shared)
    set(vmap_hdf5_target hdf5::hdf5-shared)
elseif(TARGET hdf5::hdf5)
    set(vmap_hdf5_target hdf5::hdf5)
elseif(TARGET hdf5-shared)
    set(vmap_hdf5_target hdf5-shared)
else()
    set(vmap_hdf5_root "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    if(NOT EXISTS "${vmap_hdf5_root}/lib/hdf5.lib")
        set(vmap_hdf5_root "${VMAP_VCPKG_ROOT}/packages/hdf5_x64-windows")
    endif()
    if(NOT EXISTS "${vmap_hdf5_root}/lib/hdf5.lib")
        message(FATAL_ERROR "NOAA GMGSI requires the existing HDF5 C API package")
    endif()
    add_library(VMapHdf5 SHARED IMPORTED)
    set_target_properties(VMapHdf5 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${vmap_hdf5_root}/include"
        IMPORTED_CONFIGURATIONS "RELEASE;DEBUG"
        IMPORTED_IMPLIB_RELEASE "${vmap_hdf5_root}/lib/hdf5.lib"
        IMPORTED_LOCATION_RELEASE "${vmap_hdf5_root}/bin/hdf5.dll"
        IMPORTED_IMPLIB_DEBUG "${vmap_hdf5_root}/debug/lib/hdf5_D.lib"
        IMPORTED_LOCATION_DEBUG "${vmap_hdf5_root}/debug/bin/hdf5_D.dll"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE
        MAP_IMPORTED_CONFIG_MINSIZEREL RELEASE)
    set_source_files_properties(NoaaGmgsi.cpp PROPERTIES COMPILE_DEFINITIONS H5_BUILT_AS_DYNAMIC_LIB)
    set(vmap_hdf5_target VMapHdf5)
    set(vmap_szip_root "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    if(NOT EXISTS "${vmap_szip_root}/bin/szip.dll")
        set(vmap_szip_root "${VMAP_VCPKG_ROOT}/packages/libaec_x64-windows")
    endif()
    add_custom_command(TARGET SceneCore POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:VMapHdf5>" "$<TARGET_FILE_DIR:SceneCore>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${vmap_szip_root}/$<$<CONFIG:Debug>:debug/>bin/szip.dll"
            "$<TARGET_FILE_DIR:SceneCore>"
        VERBATIM)
endif()
target_link_libraries(SceneCore PRIVATE ${vmap_hdf5_target})
