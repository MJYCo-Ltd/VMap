add_library(VsgExtern STATIC
    VsgExtern.cpp
)
target_include_directories(VsgExtern PUBLIC
    ${CMAKE_SOURCE_DIR}/Inc
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(VsgExtern PUBLIC vsg::vsg)
target_compile_definitions(VsgExtern PRIVATE OSGEXTERN_LIBRARY)
