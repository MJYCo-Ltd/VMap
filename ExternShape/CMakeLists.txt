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

set_target_properties(ExternShape PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Bin
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Bin
    LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Lib
    LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Lib
    ARCHIVE_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Lib
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Lib
    OUTPUT_NAME ExternShape
    DEBUG_POSTFIX d
)
