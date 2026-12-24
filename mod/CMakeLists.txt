cmake_minimum_required(VERSION 3.21)

project(CyberpunkVisionDataCollector VERSION 0.36.37 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build the plugin with MSVC for Windows x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Versioned REDGraph host and headers: never fetch a second host revision.
set(CVDC_REDGRAPH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/REDGraph")
file(READ "${CVDC_REDGRAPH_DIR}/UPSTREAM.json" CVDC_REDGRAPH_MANIFEST)
string(JSON CVDC_RG_COMMIT GET "${CVDC_REDGRAPH_MANIFEST}" upstream_commit)
string(JSON CVDC_RG_REVISION GET "${CVDC_REDGRAPH_MANIFEST}" integration_revision)
string(JSON CVDC_RG_BUILD_ID GET "${CVDC_REDGRAPH_MANIFEST}" build_id)
string(JSON CVDC_RG_BUILD_ABI GET "${CVDC_REDGRAPH_MANIFEST}" build_info_abi)
string(JSON CVDC_RG_MASK_API GET "${CVDC_REDGRAPH_MANIFEST}" mask_api_version)
string(JSON CVDC_RG_INSTANCE_API GET "${CVDC_REDGRAPH_MANIFEST}" instance_owner_api_version)
string(JSON CVDC_RG_CAMERA_API GET "${CVDC_REDGRAPH_MANIFEST}" camera_api_version)
string(JSON CVDC_RG_SKINNING_API GET "${CVDC_REDGRAPH_MANIFEST}" skinning_api_version)
string(JSON CVDC_RG_UPSTREAM_VERSION GET "${CVDC_REDGRAPH_MANIFEST}" upstream_version)
string(JSON CVDC_RED4EXT_COMMIT GET "${CVDC_REDGRAPH_MANIFEST}" red4ext_sdk_commit)
if(NOT CVDC_RG_BUILD_ID STREQUAL "${CVDC_RG_UPSTREAM_VERSION}+cvdc.${CVDC_RG_REVISION}")
    message(FATAL_ERROR "REDGraph build_id must identify the upstream version and CVDC revision")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CVDC_REDGRAPH_DIR}/UPSTREAM.json")

# Keep dependency checkouts shared by Debug and Release, inside the ignored build directory.
include(FetchContent)
set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps")
set(RED4EXT_HEADER_ONLY ON CACHE BOOL "Use the RED4ext SDK headers" FORCE)
FetchContent_Declare(
    red4ext_sdk
    GIT_REPOSITORY https://github.com/WopsS/RED4ext.SDK.git
    GIT_TAG ${CVDC_RED4EXT_COMMIT}
    GIT_SUBMODULES ""
)
FetchContent_MakeAvailable(red4ext_sdk)

set(RG_BUILD_SELFTEST OFF CACHE BOOL "Upstream self-test plugins are not part of this mod" FORCE)
set(RG_BUILD_EXAMPLE OFF CACHE BOOL "Upstream example plugins are not part of this mod" FORCE)
set(RG_NATIVE_HOST ON CACHE BOOL "Build the actual render host" FORCE)
add_subdirectory(third_party/REDGraph)
if(NOT TARGET redgraph)
    message(FATAL_ERROR "REDGraph host was not configured")
endif()
target_link_libraries(redgraph PRIVATE bcrypt)
target_compile_definitions(redgraph PRIVATE
    RG_CVDC_BUILD_ID="${CVDC_RG_BUILD_ID}"
    RG_CVDC_UPSTREAM_COMMIT="${CVDC_RG_COMMIT}"
    RG_CVDC_REVISION=${CVDC_RG_REVISION}
    RG_CVDC_BUILD_ABI=${CVDC_RG_BUILD_ABI}
    RG_CVDC_MASK_API=${CVDC_RG_MASK_API}
    RG_CVDC_CAMERA_API=${CVDC_RG_CAMERA_API}
    RG_CVDC_SKINNING_API=${CVDC_RG_SKINNING_API})

# Compile the embedded diagnostic PS with Windows SDK DXC; only bytecode is linked into the DLL.
# The generated HLSL/header stay in build/, so no shader sources or compiler DLLs enter the mod package.
string(REGEX REPLACE "[/\\\\]+$" "" CVDC_WINDOWS_SDK_VERSION "$ENV{WindowsSDKVersion}")
find_program(CVDC_DXC_EXECUTABLE NAMES dxc
    HINTS "$ENV{WindowsSdkDir}/bin/${CVDC_WINDOWS_SDK_VERSION}/x64"
    REQUIRED)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/render_collector.cpp")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/render_collector.cpp" CVDC_RENDER_SOURCE)
string(REGEX MATCH "R\"cvdc\\((.*)\\)cvdc\"" CVDC_SHADER_MATCH "${CVDC_RENDER_SOURCE}")
if(NOT CVDC_SHADER_MATCH)
    message(FATAL_ERROR "Cannot find the embedded diagnostic overlay shader in render_collector.cpp.")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/diagnostic_overlay.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(
    OUTPUT "${CMAKE_BINARY_DIR}/diagnostic_overlay_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T ps_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/diagnostic_overlay_shader.hpp" -Vn CVDCOverlayPixelShader
        "${CMAKE_BINARY_DIR}/diagnostic_overlay.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/diagnostic_overlay.hlsl"
    VERBATIM
)

# GPU resolve uses the same depth agreement rule as native validation.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CVDC_REDGRAPH_DIR}/src/core/instance_mask.cpp")
file(READ "${CVDC_REDGRAPH_DIR}/src/core/instance_mask.cpp" CVDC_MASK_SOURCE)
string(REGEX MATCH "R\"resolve\\((.*)\\)resolve\"" CVDC_MASK_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_MASK_MATCH)
    message(FATAL_ERROR "Missing embedded mask resolve CS")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/mask_resolve.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/mask_resolve_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E resolve -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/mask_resolve_shader.hpp" -Vn CVDCMaskResolve
        "${CMAKE_BINARY_DIR}/mask_resolve.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/mask_resolve.hlsl" VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/mask_merge_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E merge -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/mask_merge_shader.hpp" -Vn CVDCMaskMerge
        "${CMAKE_BINARY_DIR}/mask_resolve.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/mask_resolve.hlsl" VERBATIM)
add_custom_target(cvdc_mask_resolve DEPENDS "${CMAKE_BINARY_DIR}/mask_resolve_shader.hpp" "${CMAKE_BINARY_DIR}/mask_merge_shader.hpp")
add_dependencies(redgraph cvdc_mask_resolve)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/mask_resolve_shader.hpp" "${CMAKE_BINARY_DIR}/mask_merge_shader.hpp")
string(REGEX MATCH "R\"palette\\((.*)\\)palette\"" CVDC_PALETTE_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_PALETTE_MATCH)
    message(FATAL_ERROR "Missing embedded GPU palette copy shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/palette_copy.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/palette_copy_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/palette_copy_shader.hpp" -Vn CVDCPaletteCopy
        "${CMAKE_BINARY_DIR}/palette_copy.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/palette_copy.hlsl" VERBATIM)
add_custom_target(cvdc_palette_copy DEPENDS "${CMAKE_BINARY_DIR}/palette_copy_shader.hpp")
add_dependencies(redgraph cvdc_palette_copy)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/palette_copy_shader.hpp")

string(REGEX MATCH "R\"camera\\((.*)\\)camera\"" CVDC_CAMERA_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_CAMERA_MATCH)
    message(FATAL_ERROR "Missing embedded GPU camera copy shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/camera_copy.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/camera_copy_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/camera_copy_shader.hpp" -Vn CVDCCameraCopy
        "${CMAKE_BINARY_DIR}/camera_copy.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/camera_copy.hlsl" VERBATIM)
add_custom_target(cvdc_camera_copy DEPENDS "${CMAKE_BINARY_DIR}/camera_copy_shader.hpp")
add_dependencies(redgraph cvdc_camera_copy)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/camera_copy_shader.hpp")
string(REGEX MATCH "R\"depthconstants\\((.*)\\)depthconstants\"" CVDC_DEPTH_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_DEPTH_MATCH)
    message(FATAL_ERROR "Missing embedded depth constants copy shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/depth_constants.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/depth_constants_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/depth_constants_shader.hpp" -Vn CVDCDepthConstants
        "${CMAKE_BINARY_DIR}/depth_constants.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/depth_constants.hlsl" VERBATIM)
add_custom_target(cvdc_depth_constants DEPENDS "${CMAKE_BINARY_DIR}/depth_constants_shader.hpp")
add_dependencies(redgraph cvdc_depth_constants)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/depth_constants_shader.hpp")


# Selected PS dither diagnostics read its actual b0, b7 and (when state-proven) t67.
string(REGEX MATCH "R\"ditherprobe\\((.*)\\)ditherprobe\"" CVDC_DITHER_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_DITHER_MATCH)
    message(FATAL_ERROR "Missing embedded dither diagnostics shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/dither_probe.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/dither_constants_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E constants -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/dither_constants_shader.hpp" -Vn CVDCDitherConstants "${CMAKE_BINARY_DIR}/dither_probe.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/dither_probe.hlsl" VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/dither_noise_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E noise -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/dither_noise_shader.hpp" -Vn CVDCDitherNoise "${CMAKE_BINARY_DIR}/dither_probe.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/dither_probe.hlsl" VERBATIM)
add_custom_target(cvdc_dither_probe DEPENDS "${CMAKE_BINARY_DIR}/dither_constants_shader.hpp" "${CMAKE_BINARY_DIR}/dither_noise_shader.hpp")
add_dependencies(redgraph cvdc_dither_probe)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/dither_constants_shader.hpp" "${CMAKE_BINARY_DIR}/dither_noise_shader.hpp")

# Optional D32 ROI reads for material diagnostics. The original source is
# already in a compatible read-only state; the shader only reads its SRV.
set(CVDC_MATERIAL_PROBE_SOURCE_FILE "${CVDC_REDGRAPH_DIR}/src/core/material_probe.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CVDC_MATERIAL_PROBE_SOURCE_FILE}")
file(READ "${CVDC_MATERIAL_PROBE_SOURCE_FILE}" CVDC_MATERIAL_PROBE_SOURCE)
string(REGEX MATCH "R\"materialdepth\\((.*)\\)materialdepth\"" CVDC_MATERIAL_DEPTH_MATCH "${CVDC_MATERIAL_PROBE_SOURCE}")
if(NOT CVDC_MATERIAL_DEPTH_MATCH)
    message(FATAL_ERROR "Missing embedded material D32 diagnostic shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/material_depth.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/material_depth_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/material_depth_shader.hpp" -Vn CVDCMaterialDepth "${CMAKE_BINARY_DIR}/material_depth.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/material_depth.hlsl" VERBATIM)
add_custom_target(cvdc_material_depth DEPENDS "${CMAKE_BINARY_DIR}/material_depth_shader.hpp")
add_dependencies(redgraph cvdc_material_depth)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/material_depth_shader.hpp")

set(CVDC_TRANSPARENT_SOURCE_FILE "${CVDC_REDGRAPH_DIR}/src/core/transparent_mask.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CVDC_TRANSPARENT_SOURCE_FILE}")
file(READ "${CVDC_TRANSPARENT_SOURCE_FILE}" CVDC_TRANSPARENT_SOURCE)
string(REGEX MATCH "R\"transparentdepth\\((.*)\\)transparentdepth\"" CVDC_TRANSPARENT_MATCH "${CVDC_TRANSPARENT_SOURCE}")
if(NOT CVDC_TRANSPARENT_MATCH)
    message(FATAL_ERROR "Missing embedded transparent mask depth shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/transparent_depth.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/transparent_depth_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/transparent_depth_shader.hpp" -Vn CVDCTransparentDepth "${CMAKE_BINARY_DIR}/transparent_depth.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/transparent_depth.hlsl" VERBATIM)
add_custom_target(cvdc_transparent_depth DEPENDS "${CMAKE_BINARY_DIR}/transparent_depth_shader.hpp")
add_dependencies(redgraph cvdc_transparent_depth)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/transparent_depth_shader.hpp")

target_include_directories(redgraph PRIVATE "${CMAKE_BINARY_DIR}")

# Read-only depth transfer. Game depth resources never change state here.
string(REGEX MATCH "R\"depthread\\((.*)\\)depthread\"" CVDC_DEPTH_READ_MATCH "${CVDC_MASK_SOURCE}")
if(NOT CVDC_DEPTH_READ_MATCH)
    message(FATAL_ERROR "Missing embedded read-only depth shader")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/depth_read.hlsl" CONTENT "${CMAKE_MATCH_1}" @ONLY)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/depth_read_shader.hpp"
    COMMAND "${CVDC_DXC_EXECUTABLE}" -T cs_6_0 -E main -O3 -WX
        -Fh "${CMAKE_BINARY_DIR}/depth_read_shader.hpp" -Vn CVDCDepthRead "${CMAKE_BINARY_DIR}/depth_read.hlsl"
    DEPENDS "${CMAKE_BINARY_DIR}/depth_read.hlsl" VERBATIM)
add_custom_target(cvdc_depth_read DEPENDS "${CMAKE_BINARY_DIR}/depth_read_shader.hpp")
add_dependencies(redgraph cvdc_depth_read)
target_sources(redgraph PRIVATE "${CMAKE_BINARY_DIR}/depth_read_shader.hpp")

add_library(CyberpunkVisionDataCollector SHARED
    "${CMAKE_BINARY_DIR}/diagnostic_overlay_shader.hpp"
    src/plugin.cpp
    src/settings.cpp
    src/settings.hpp
    src/capture.cpp
    src/capture.hpp
    src/game_collector.cpp
    src/game_collector.hpp
    src/render_collector.cpp
    src/render_collector.hpp
    src/frame_readback.cpp
    src/frame_readback.hpp
)
target_include_directories(CyberpunkVisionDataCollector SYSTEM PRIVATE "${CMAKE_BINARY_DIR}")
target_link_libraries(CyberpunkVisionDataCollector PRIVATE REDGraph::api RED4ext::SDK user32 ole32 shell32 uuid)
target_compile_definitions(CyberpunkVisionDataCollector PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    CVDC_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    CVDC_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    CVDC_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    CVDC_RG_COMMIT="${CVDC_RG_COMMIT}"
    CVDC_RG_REVISION=${CVDC_RG_REVISION}
    CVDC_RG_BUILD_ID="${CVDC_RG_BUILD_ID}"
    CVDC_RG_BUILD_ABI=${CVDC_RG_BUILD_ABI}
    CVDC_RG_MASK_API=${CVDC_RG_MASK_API}
    CVDC_RG_INSTANCE_API=${CVDC_RG_INSTANCE_API}
    CVDC_RG_SKINNING_API=${CVDC_RG_SKINNING_API}
    CVDC_RG_CAMERA_API=${CVDC_RG_CAMERA_API}
)
target_compile_options(CyberpunkVisionDataCollector PRIVATE /W4 /permissive- /utf-8)

# Standalone GPU fixtures use user-local game shader containers passed at
# execution time. They are explicitly built and never installed by CPack.
add_executable(cvdc_native_id_shader_catalog_test EXCLUDE_FROM_ALL tests/native_id_shader_catalog_test.cpp)
target_include_directories(cvdc_native_id_shader_catalog_test PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include")
target_compile_definitions(cvdc_native_id_shader_catalog_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(cvdc_native_id_shader_catalog_test PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(cvdc_native_id_shader_catalog_test PRIVATE d3d12 dxgi dxguid ole32 user32 advapi32)
add_executable(cvdc_renderer_id_empty_test EXCLUDE_FROM_ALL tests/renderer_id_empty_test.cpp)
target_include_directories(cvdc_renderer_id_empty_test PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(cvdc_renderer_id_empty_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(cvdc_renderer_id_empty_test PRIVATE /W4 /permissive- /utf-8)
add_executable(cvdc_renderer_id_recovery_test EXCLUDE_FROM_ALL tests/renderer_id_recovery_test.cpp)
target_include_directories(cvdc_renderer_id_recovery_test PRIVATE "${CVDC_REDGRAPH_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(cvdc_renderer_id_recovery_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(cvdc_renderer_id_recovery_test PRIVATE /W4 /permissive- /utf-8)
add_executable(cvdc_depth_material_replay_test EXCLUDE_FROM_ALL
    "${CVDC_REDGRAPH_DIR}/selftest/depth_material_replay_test.cpp"
    "${CVDC_REDGRAPH_DIR}/src/core/native_id_shader.cpp")
target_include_directories(cvdc_depth_material_replay_test PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include")
target_compile_definitions(cvdc_depth_material_replay_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(cvdc_depth_material_replay_test PRIVATE d3d12 dxgi dxguid ole32 user32 advapi32)
add_executable(transparent_coverage_gpu EXCLUDE_FROM_ALL
    "${CVDC_REDGRAPH_DIR}/selftest/transparent_coverage_gpu.cpp" "${CVDC_REDGRAPH_DIR}/src/core/native_id_shader.cpp")
target_include_directories(transparent_coverage_gpu PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include")
target_link_libraries(transparent_coverage_gpu PRIVATE d3d12 dxgi d3dcompiler dxguid ole32 user32 advapi32)
add_executable(cvdc_transparent_mask_gpu EXCLUDE_FROM_ALL
    "${CVDC_REDGRAPH_DIR}/selftest/transparent_mask_gpu.cpp" "${CVDC_TRANSPARENT_SOURCE_FILE}")
add_dependencies(cvdc_transparent_mask_gpu cvdc_transparent_depth)
target_include_directories(cvdc_transparent_mask_gpu PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include" "${CMAKE_BINARY_DIR}")
target_link_libraries(cvdc_transparent_mask_gpu PRIVATE d3d12 dxgi dxguid)
add_executable(cvdc_tagged_depth_copy_gpu EXCLUDE_FROM_ALL "${CVDC_REDGRAPH_DIR}/selftest/tagged_depth_copy_gpu.cpp")
target_include_directories(cvdc_tagged_depth_copy_gpu PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include")
target_compile_definitions(cvdc_tagged_depth_copy_gpu PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(cvdc_tagged_depth_copy_gpu PRIVATE d3d12 dxgi dxguid)
add_executable(cvdc_transparent_mask_test EXCLUDE_FROM_ALL tests/transparent_mask_test.cpp)
target_include_directories(cvdc_transparent_mask_test PRIVATE "${CVDC_REDGRAPH_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(cvdc_transparent_mask_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(cvdc_transparent_mask_test PRIVATE /W4 /permissive- /utf-8)
add_executable(cvdc_vrs_map_test EXCLUDE_FROM_ALL "${CVDC_REDGRAPH_DIR}/selftest/vrs_map_test.cpp")
target_include_directories(cvdc_vrs_map_test PRIVATE "${CVDC_REDGRAPH_DIR}/src" "${CVDC_REDGRAPH_DIR}/include")
target_compile_definitions(cvdc_vrs_map_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(cvdc_vrs_map_test PRIVATE d3d12 dxgi d3dcompiler)

# Feed IntelliSense in the versioned Visual Studio project from the actual CMake target.
file(GENERATE
    OUTPUT "${CMAKE_BINARY_DIR}/intellisense-$<CONFIG>.props"
    CONTENT "<Project xmlns=\"http://schemas.microsoft.com/developer/msbuild/2003\">
  <PropertyGroup>
    <AdditionalOptions>/std:c++${CMAKE_CXX_STANDARD} $(AdditionalOptions)</AdditionalOptions>
    <NMakeIncludeSearchPath>$<JOIN:$<TARGET_PROPERTY:CyberpunkVisionDataCollector,INCLUDE_DIRECTORIES>,;>;$(NMakeIncludeSearchPath)</NMakeIncludeSearchPath>
    <NMakePreprocessorDefinitions>$<JOIN:$<TARGET_PROPERTY:CyberpunkVisionDataCollector,COMPILE_DEFINITIONS>,;>;$(NMakePreprocessorDefinitions)</NMakePreprocessorDefinitions>
  </PropertyGroup>
</Project>
"
)

# Release is a ready-to-package mod tree; Debug keeps its existing flat layout.
set(CVDC_RUNTIME_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>$<$<CONFIG:Release>:/red4ext/plugins/CyberpunkVisionDataCollector>")
set_target_properties(CyberpunkVisionDataCollector PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CVDC_RUNTIME_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols/Release"
)
add_custom_command(TARGET CyberpunkVisionDataCollector POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${red4ext_sdk_SOURCE_DIR}/LICENSE.md"
        "$<TARGET_FILE_DIR:CyberpunkVisionDataCollector>/RED4ext.SDK.LICENSE.md"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CVDC_REDGRAPH_DIR}/LICENSE"
        "$<TARGET_FILE_DIR:CyberpunkVisionDataCollector>/REDGraph.API.LICENSE.md"
    BYPRODUCTS "${CVDC_RUNTIME_DIR}/RED4ext.SDK.LICENSE.md" "${CVDC_RUNTIME_DIR}/REDGraph.API.LICENSE.md"
    VERBATIM
)

# Both DLLs use one CMake graph and one release tree.
set_target_properties(redgraph PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/red4ext/plugins/REDGraph"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols/$<CONFIG>")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/redgraph-intellisense-$<CONFIG>.props"
    CONTENT "<Project xmlns=\"http://schemas.microsoft.com/developer/msbuild/2003\">
  <PropertyGroup>
    <AdditionalOptions>/std:c++20 $(AdditionalOptions)</AdditionalOptions>
    <NMakeIncludeSearchPath>$<JOIN:$<TARGET_PROPERTY:redgraph,INCLUDE_DIRECTORIES>,;>;$(NMakeIncludeSearchPath)</NMakeIncludeSearchPath>
    <NMakePreprocessorDefinitions>$<JOIN:$<TARGET_PROPERTY:redgraph,COMPILE_DEFINITIONS>,;>;$(NMakePreprocessorDefinitions)</NMakePreprocessorDefinitions>
  </PropertyGroup>
</Project>")

# Install rules are the package allow-list. Never zip arbitrary files from build/.
install(TARGETS CyberpunkVisionDataCollector RUNTIME
    DESTINATION red4ext/plugins/CyberpunkVisionDataCollector CONFIGURATIONS Release)
install(TARGETS redgraph RUNTIME DESTINATION red4ext/plugins/REDGraph CONFIGURATIONS Release)
install(FILES "${red4ext_sdk_SOURCE_DIR}/LICENSE.md"
    DESTINATION red4ext/plugins/CyberpunkVisionDataCollector RENAME RED4ext.SDK.LICENSE.md CONFIGURATIONS Release)
install(FILES "${CVDC_REDGRAPH_DIR}/LICENSE"
    DESTINATION red4ext/plugins/CyberpunkVisionDataCollector RENAME REDGraph.API.LICENSE.md CONFIGURATIONS Release)
install(FILES "${CVDC_REDGRAPH_DIR}/LICENSE" "${CVDC_REDGRAPH_DIR}/UPSTREAM.json"
    DESTINATION red4ext/plugins/REDGraph CONFIGURATIONS Release)
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_NAME CyberpunkVisionDataCollector)
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "CyberpunkVisionDataCollector-${PROJECT_VERSION}")
set(CPACK_OUTPUT_FILE_PREFIX "${CMAKE_BINARY_DIR}/bin")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
include(CPack)
add_custom_target(cvdc_build DEPENDS CyberpunkVisionDataCollector redgraph)
add_custom_target(cvdc_release
    COMMAND "${CMAKE_CPACK_COMMAND}" --config "${CMAKE_BINARY_DIR}/CPackConfig.cmake" -C Release
    DEPENDS CyberpunkVisionDataCollector redgraph
    COMMENT "Packaging the collector and pinned REDGraph in one ZIP"
    VERBATIM)
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES
    "${CMAKE_BINARY_DIR}/bin/${CPACK_PACKAGE_FILE_NAME}.zip")
