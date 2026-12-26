add_library(ExternShape SHARED
    MapCircle.cpp
    MapRectange.cpp
    MapArc.cpp
    MapExternLine.cpp
    MapPlaceNode.cpp
)

target_include_directories(ExternShape
    PUBLIC
        ${CMAKE_SOURCE_DIR}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc
        ${VMAP_VERSIONMATH_ROOT}/Inc/Math
    PRIVATE
        ${CMAKE_SOURCE_DIR}/Private
)

target_compile_definitions(ExternShape PRIVATE EXTERNMAPSHAPE_LIBRARY)

target_link_libraries(ExternShape
    PUBLIC
        SceneCore
        Qt6::Core
        Qt6::Gui
        ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib
        ${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.lib
)

vmap_output(ExternShape)
