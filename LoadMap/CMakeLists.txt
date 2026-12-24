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

set_target_properties(LoadMap PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/Bin
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/Bin
    DEBUG_POSTFIX d
)

add_custom_command(TARGET LoadMap POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/Bin/Data/Earth/earth-image
    COMMAND ${VMAP_QT_ROOT}/bin/windeployqt.exe
        --no-translations
        $<TARGET_FILE:LoadMap>
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${VMAP_VSGCS_ROOT}/share/vsgCs
        ${CMAKE_SOURCE_DIR}/Bin/share/vsgCs
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${VMAP_VERSIONMATH_ROOT}/Lib/Math.dll
        ${CMAKE_SOURCE_DIR}/Bin/Math.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${VMAP_VERSIONMATH_ROOT}/Lib/GisMath.dll
        ${CMAKE_SOURCE_DIR}/Bin/GisMath.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${VMAP_VERSIONMATH_ROOT}/Lib/Satellite.dll
        ${CMAKE_SOURCE_DIR}/Bin/Satellite.dll
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${VMAP_VCPKG_ROOT}/installed/x64-windows/bin
        ${CMAKE_SOURCE_DIR}/Bin
)
