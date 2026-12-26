add_executable(LoadQmlMap
    main.cpp
    AppGlobal.cpp
    AppGlobal.h
    PlotMap.cpp
    PlotMap.h
)

target_include_directories(LoadQmlMap PRIVATE
    ${CMAKE_SOURCE_DIR}/Inc
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${VMAP_VERSIONMATH_ROOT}/Inc
    ${VMAP_VERSIONMATH_ROOT}/Inc/Math)

target_link_libraries(LoadQmlMap PRIVATE
    SceneCore
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    ${VMAP_VERSIONMATH_ROOT}/Lib/Math.lib
    ${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.lib)

vmap_example(LoadQmlMap LoadQmlMap.qml)
