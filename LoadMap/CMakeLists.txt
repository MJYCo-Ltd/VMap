add_executable(LoadMap
    main.cpp
    mainwindow.cpp
    mainwindow.h
)

target_include_directories(LoadMap PRIVATE
    ${CMAKE_SOURCE_DIR}/Inc
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${VMAP_VERSIONMATH_ROOT}/Inc
    ${VMAP_VERSIONMATH_ROOT}/Inc/Math)

target_link_libraries(LoadMap PRIVATE
    SceneCore
    ExternShape
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib
    ${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.lib
    ${VMAP_VERSIONMATH_ROOT}/Lib/Satellite.lib)

vmap_example(LoadMap)
