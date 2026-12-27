get_target_property(vmap_cs_type vsgCs TYPE)
if(NOT vmap_cs_type STREQUAL "STATIC_LIBRARY")
    message(FATAL_ERROR "SceneRuntime needs the static vsgCs 1.1.0 archive")
endif()
set(VMAP_VSGCS_SOURCE_DIR "${VMAP_VSGCS_ROOT}/../src/vsgCs" CACHE PATH
    "Matching vsgCs sources (including its private OpThreadTaskProcessor header)")

function(vmap_scene_source unit expected)
    set(input "${VMAP_VSGCS_SOURCE_DIR}/${unit}.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" code)
    string(REPLACE "\r\n" "\n" code "${code}")
    string(SHA256 hash "${code}")
    if(NOT hash STREQUAL expected)
        message(FATAL_ERROR "Unsupported ${input} (${hash}). Review the vsgCs 1.1.0 scene adapter before updating.")
    endif()
    if(unit STREQUAL "RuntimeEnvironment")
        string(REPLACE "static auto runtimeEnvironment = RuntimeEnvironment::create();"
            "auto runtimeEnvironment = SceneRuntime::Current().Environment();" code "${code}")
        # Registration owns curl for the entire process, including overlapping scenes.
        string(REPLACE "curl_global_init(CURL_GLOBAL_ALL);" "" code "${code}")
        string(REPLACE "curl_global_cleanup();" "" code "${code}")
    elseif(unit STREQUAL "OpThreadTaskProcessor")
        string(REPLACE "static AsyncSystemWrapper wrapper;"
            "auto& wrapper = SceneRuntime::Current().Async();" code "${code}")
        string(REPLACE "std::make_shared<OpThreadTaskProcessor>(4)"
            "SceneRuntime::CreateProcessor()" code "${code}")
    elseif(unit STREQUAL "vsgResourcePreparer")
        # Upstream writes an unguarded diagnostic flag on every deletion queue.
        string(REPLACE "int runningDeletion = 0;" "thread_local int runningDeletion = 0;" code "${code}")
    elseif(unit STREQUAL "CompilableImage")
        # Preserve synchronous raster upload and its completion fence. Both
        # Viewer::compile and CompileManager::compile may reach this command;
        # isolate the actual Context, not merely its scene or TransferTask.
        string(REPLACE "void CompilableImage::compile(vsg::Context &context)\n{"
            "void CompilableImage::compile(vsg::Context &context)\n{\n    SceneGpu::IsolateStaging(context);"
            code "${code}")
        string(PREPEND code "#include \"SceneGpu.h\"\n")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/scene_${unit}.cpp")
    file(CONFIGURE OUTPUT "${output}" CONTENT "#include \"SceneRuntime.h\"\n@code@" @ONLY)
    set_source_files_properties("${output}" PROPERTIES SKIP_AUTOGEN ON
        INCLUDE_DIRECTORIES "${VMAP_VSGCS_SOURCE_DIR}")
    target_sources(SceneCore PRIVATE "${output}")
endfunction()

vmap_scene_source(RuntimeEnvironment fbb1af042a6c481bacefc9cdb4cf169be9d6326b603bfbbf6db5b87063a447f5)
vmap_scene_source(OpThreadTaskProcessor fca4447aeef39d352b274192c7ec2707e07b6909d72abac54d1f63341e8ab1f0)
vmap_scene_source(vsgResourcePreparer d7094bb28120339faa30c3ad1ff3a652d58f54eae5682ef4b9f5fa3114c849c9)
vmap_scene_source(CompilableImage 3784d96149a756f57acade65694ff45b57cb6c4f8f45f279e522a29e39b7e688)
set_property(SOURCE SceneRuntime.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${VMAP_VSGCS_SOURCE_DIR}")
target_link_libraries(SceneCore PRIVATE CURL::libcurl_shared OpenSSL::SSL)
