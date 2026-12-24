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

set_target_properties(LoadQmlMap PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Bin
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Bin
    DEBUG_POSTFIX d
    AUTOMOC ON
)

add_custom_command(TARGET LoadQmlMap POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/LoadQmlMap.qml
        ${CMAKE_SOURCE_DIR}/Bin/LoadQmlMap.qml
    COMMAND ${VMAP_QT_ROOT}/bin/windeployqt.exe
        --qmldir ${CMAKE_CURRENT_SOURCE_DIR}
        --no-translations
        $<TARGET_FILE:LoadQmlMap>
)
