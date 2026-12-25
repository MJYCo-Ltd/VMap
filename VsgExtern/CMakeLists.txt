add_library(VsgExtern STATIC
    VsgExtern.cpp
    FlashAbility.cpp
    FlatAbility.cpp
    NodeAbilityManager.cpp
)
target_include_directories(VsgExtern PRIVATE
    ${CMAKE_SOURCE_DIR}/Inc
    ${CMAKE_SOURCE_DIR}/Private
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(VsgExtern PRIVATE vsg::vsg)
