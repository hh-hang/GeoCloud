cmake_minimum_required(VERSION 3.24)
project(GeoCloud LANGUAGES CXX)
# GeoCloud：面向瘦客户端的服务端地理空间云渲染（支持 NVIDIA NVENC 与 AMD AMF 双后端）。
# 见 docs/BACKEND.md
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Windows x64 required")
endif()
if(MSVC)
  # 源文件是 UTF-8。中文 Windows 默认代码页 936 会把行尾字节当成续行，吞掉下一行。
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()

# 视频编码后端配置：
# - AMD AMF：AUTO 模式下在 .local-deps/amf（或 -DGEOCLOUD_AMF_ROOT=...）检测到 AMF 头文件时启用，
#   运行时动态加载系统自带 amfrt64.dll，零额外二进制分发依赖。
# - NVIDIA CUDA + NVENC：AUTO 模式下同时检测到 CUDA 编译器与 nvEncodeAPI.h 时自动启用；
#   A 卡开发机可直接 -DGEOCLOUD_ENABLE_CUDA=OFF 跳过 CUDA/NVENC 编译。
set(GEOCLOUD_ENABLE_CUDA "AUTO" CACHE STRING "Enable NVIDIA CUDA + NVENC backend (AUTO, ON, OFF)")
set_property(CACHE GEOCLOUD_ENABLE_CUDA PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${GEOCLOUD_ENABLE_CUDA}" _geocloud_cuda_mode)
if(NOT _geocloud_cuda_mode MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "GEOCLOUD_ENABLE_CUDA must be AUTO, ON, or OFF (got: ${GEOCLOUD_ENABLE_CUDA})")
endif()

set(GEOCLOUD_ENABLE_AMF "AUTO" CACHE STRING "Enable AMD AMF Vulkan backend (AUTO, ON, OFF)")
set_property(CACHE GEOCLOUD_ENABLE_AMF PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${GEOCLOUD_ENABLE_AMF}" _geocloud_amf_mode)
if(NOT _geocloud_amf_mode MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "GEOCLOUD_ENABLE_AMF must be AUTO, ON, or OFF (got: ${GEOCLOUD_ENABLE_AMF})")
endif()

set(NVENC_SDK_ROOT "$ENV{NVENC_SDK_ROOT}" CACHE PATH "NVIDIA Video Codec SDK root")
set(GEOCLOUD_AMF_ROOT "$ENV{AMF_ROOT}" CACHE PATH "AMD AMF headers root")
if(NOT GEOCLOUD_AMF_ROOT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.local-deps/amf")
  set(GEOCLOUD_AMF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.local-deps/amf" CACHE PATH "AMD AMF headers root" FORCE)
endif()

set(GEOCLOUD_HAS_CUDA OFF)
set(GEOCLOUD_HAS_NVENC OFF)
set(GEOCLOUD_HAS_AMF OFF)

if(NOT _geocloud_cuda_mode STREQUAL "OFF")
  find_path(NVENC_INCLUDE_DIR nvEncodeAPI.h HINTS "${NVENC_SDK_ROOT}/Interface" "${NVENC_SDK_ROOT}/include")
  include(CheckLanguage)
  check_language(CUDA)
  if(CMAKE_CUDA_COMPILER AND NVENC_INCLUDE_DIR)
    # 默认探测本机构建 GPU；部署构建可用 -DCMAKE_CUDA_ARCHITECTURES=89
    # （或分号分隔的架构列表）覆盖。
    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES AND NOT DEFINED ENV{CUDAARCHS})
      set(CMAKE_CUDA_ARCHITECTURES native CACHE STRING "CUDA GPU architectures")
    endif()
    enable_language(CUDA)
    if(MSVC)
      add_compile_options("$<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>")
    endif()
    find_package(CUDAToolkit REQUIRED)
    set(GEOCLOUD_HAS_CUDA ON)
    set(GEOCLOUD_HAS_NVENC ON)
  elseif(_geocloud_cuda_mode STREQUAL "ON")
    if(NOT CMAKE_CUDA_COMPILER)
      message(FATAL_ERROR "GEOCLOUD_ENABLE_CUDA=ON requires CUDA Toolkit (nvcc not found).")
    endif()
    message(FATAL_ERROR "GEOCLOUD_ENABLE_CUDA=ON requires nvEncodeAPI.h (pass -DNVENC_SDK_ROOT=...).")
  else()
    message(STATUS "NVIDIA CUDA/NVENC not detected; CUDA/NVENC backend disabled.")
  endif()
endif()

if(NOT _geocloud_amf_mode STREQUAL "OFF")
  find_path(GEOCLOUD_AMF_INCLUDE_DIR core/VulkanAMF.h
    HINTS "${GEOCLOUD_AMF_ROOT}/amf/public/include" "${GEOCLOUD_AMF_ROOT}/include" "${GEOCLOUD_AMF_ROOT}")
  if(GEOCLOUD_AMF_INCLUDE_DIR)
    set(GEOCLOUD_HAS_AMF ON)
    message(STATUS "AMD AMF headers found: ${GEOCLOUD_AMF_INCLUDE_DIR}")
  elseif(_geocloud_amf_mode STREQUAL "ON")
    message(FATAL_ERROR "GEOCLOUD_ENABLE_AMF=ON requires AMD AMF headers (run scripts/install_deps.ps1 or pass -DGEOCLOUD_AMF_ROOT=...).")
  else()
    message(STATUS "AMD AMF headers not detected; AMF backend disabled.")
  endif()
endif()

if(NOT GEOCLOUD_HAS_NVENC AND NOT GEOCLOUD_HAS_AMF)
  message(FATAL_ERROR "No hardware video backend enabled. Install AMD AMF headers via scripts/install_deps.ps1 (for .local-deps/amf) or configure NVIDIA CUDA + -DNVENC_SDK_ROOT=....")
endif()

set(GEOCLOUD_HAS_CUDA_CACHE "${GEOCLOUD_HAS_CUDA}" CACHE INTERNAL "Whether CUDA+NVENC backend is enabled")
set(GEOCLOUD_HAS_AMF_CACHE "${GEOCLOUD_HAS_AMF}" CACHE INTERNAL "Whether AMD AMF backend is enabled")

find_package(Vulkan REQUIRED)
find_package(LibDataChannel CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(vsg CONFIG REQUIRED)
find_package(vsgXchange CONFIG REQUIRED)

add_library(geocloud_map_camera STATIC
  src/geo/vsg_map_camera.cpp)
target_compile_features(geocloud_map_camera PUBLIC cxx_std_17)
target_compile_definitions(geocloud_map_camera PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(geocloud_map_camera PUBLIC vsg::vsg nlohmann_json::nlohmann_json)
find_package(draco CONFIG REQUIRED)

add_library(geocloud_draco STATIC src/tileset/draco_glb.cpp)
target_compile_features(geocloud_draco PRIVATE cxx_std_17)
target_link_libraries(geocloud_draco PRIVATE draco::draco nlohmann_json::nlohmann_json)

add_library(geocloud_scene_resources STATIC
  src/render/shared_scene_resources.cpp
  src/cache/tile_content_cache.cpp)
target_compile_features(geocloud_scene_resources PRIVATE cxx_std_17)
target_compile_definitions(geocloud_scene_resources PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(geocloud_scene_resources PUBLIC vsg::vsg
  PRIVATE Vulkan::Vulkan vsgXchange::vsgXchange geocloud_draco)

set(_geocloud_gpu_engine_sources
  src/render/gpu_render_engine.cpp
  src/render/atmosphere_lut.cpp
  src/render/atmosphere.cpp)
if(GEOCLOUD_HAS_AMF)
  list(APPEND _geocloud_gpu_engine_sources src/render/amf_runtime.cpp)
endif()
add_library(geocloud_gpu_engine STATIC ${_geocloud_gpu_engine_sources})
target_compile_features(geocloud_gpu_engine PUBLIC cxx_std_17)
target_compile_definitions(geocloud_gpu_engine PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(geocloud_gpu_engine PUBLIC geocloud_scene_resources
  PRIVATE Vulkan::Vulkan vsgXchange::vsgXchange)
if(GEOCLOUD_HAS_AMF)
  target_compile_definitions(geocloud_gpu_engine PUBLIC GEOCLOUD_HAS_AMF=1)
  target_include_directories(geocloud_gpu_engine PUBLIC "${GEOCLOUD_AMF_INCLUDE_DIR}")
endif()
if(GEOCLOUD_HAS_CUDA)
  target_compile_definitions(geocloud_gpu_engine PUBLIC GEOCLOUD_HAS_CUDA=1 GEOCLOUD_HAS_NVENC=1)
  target_link_libraries(geocloud_gpu_engine PRIVATE CUDA::cuda_driver)
endif()

add_library(geocloud_tileset_data STATIC
  src/tileset/tileset_json.cpp
  src/tileset/sse_selector.cpp)
target_compile_features(geocloud_tileset_data PRIVATE cxx_std_17)
target_link_libraries(geocloud_tileset_data PRIVATE nlohmann_json::nlohmann_json)

# --- 运行时：geocloud_server（Render Backend 入口）---
set(_geocloud_server_sources
  src/render/geocloud_server.manifest
  src/render/main.cpp
  src/render/video_backend.cpp
  src/render/desktop_preview.cpp
  src/render/dual_share_smoke.cpp
  src/render/globe_scene.cpp
  src/render/globe_smoke.cpp
  src/imagery/stb_image_impl.cpp
  src/perf/performance_profiler.cpp
  src/perf/workload_metrics.cpp
  src/tileset/tileset_session.cpp
  src/engine/entity_collection.cpp)
if(GEOCLOUD_HAS_AMF)
  list(APPEND _geocloud_server_sources src/render/amf_backend.cpp)
endif()
if(GEOCLOUD_HAS_CUDA)
  list(APPEND _geocloud_server_sources
    src/render/nv12_convert.cu
    src/render/nvenc_backend.cpp)
endif()
add_executable(geocloud_server ${_geocloud_server_sources})
target_compile_features(geocloud_server PRIVATE cxx_std_17)
if(GEOCLOUD_HAS_CUDA)
  set_target_properties(geocloud_server PROPERTIES CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED YES)
endif()
target_compile_definitions(geocloud_server PRIVATE
  WIN32_LEAN_AND_MEAN NOMINMAX VK_USE_PLATFORM_WIN32_KHR)
target_include_directories(geocloud_server PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
target_link_libraries(geocloud_server PRIVATE
  Vulkan::Vulkan
  LibDataChannel::LibDataChannel nlohmann_json::nlohmann_json user32 gdi32
  geocloud_map_camera geocloud_gpu_engine geocloud_tileset_data
  vsg::vsg vsgXchange::vsgXchange)
if(GEOCLOUD_HAS_AMF)
  target_compile_definitions(geocloud_server PRIVATE GEOCLOUD_HAS_AMF=1)
  target_include_directories(geocloud_server PRIVATE "${GEOCLOUD_AMF_INCLUDE_DIR}")
endif()
if(GEOCLOUD_HAS_CUDA)
  target_compile_definitions(geocloud_server PRIVATE GEOCLOUD_HAS_CUDA=1 GEOCLOUD_HAS_NVENC=1)
  target_include_directories(geocloud_server PRIVATE "${NVENC_INCLUDE_DIR}")
  target_link_libraries(geocloud_server PRIVATE CUDA::cudart CUDA::cuda_driver)
endif()

find_package(GDAL CONFIG)
if(TARGET GDAL::GDAL)
  target_compile_definitions(geocloud_server PRIVATE GEOCLOUD_HAS_GDAL=1)
  target_link_libraries(geocloud_server PRIVATE GDAL::GDAL)
  if(WIN32)
    target_link_libraries(geocloud_server PRIVATE winhttp)
  endif()
endif()
find_package(Freetype)
if(Freetype_FOUND OR TARGET Freetype::Freetype)
  target_compile_definitions(geocloud_server PRIVATE GEOCLOUD_HAS_FREETYPE=1)
  target_link_libraries(geocloud_server PRIVATE Freetype::Freetype)
endif()

# Cesium Native：在线地球的瓦片后端。独立的离线工具也可以在无 Native 的环境编译。
option(GEOCLOUD_ENABLE_CESIUM "Build the Cesium Native globe backend" ON)
set(GEOCLOUD_CESIUM_NATIVE_ROOT "" CACHE PATH "cesium-native install prefix")
if(NOT GEOCLOUD_CESIUM_NATIVE_ROOT AND DEFINED ENV{CESIUM_NATIVE_ROOT})
  set(GEOCLOUD_CESIUM_NATIVE_ROOT "$ENV{CESIUM_NATIVE_ROOT}" CACHE PATH "cesium-native install prefix" FORCE)
endif()
if(NOT GEOCLOUD_CESIUM_NATIVE_ROOT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.local-deps/cesium-native/install")
  set(GEOCLOUD_CESIUM_NATIVE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.local-deps/cesium-native/install" CACHE PATH "cesium-native install prefix" FORCE)
endif()
if(GEOCLOUD_ENABLE_CESIUM AND GEOCLOUD_CESIUM_NATIVE_ROOT)
  set(_cesium_package "${GEOCLOUD_CESIUM_NATIVE_ROOT}/share/cesium-native/cmake")
  set(_cesium_vcpkg "${GEOCLOUD_CESIUM_NATIVE_ROOT}/../build/vcpkg_installed/${VCPKG_TARGET_TRIPLET}")
  if(EXISTS "${_cesium_vcpkg}/share")
    list(APPEND CMAKE_PREFIX_PATH "${_cesium_vcpkg}")
  endif()
  if(EXISTS "${_cesium_package}/Findmodp_b64.cmake")
    list(APPEND CMAKE_MODULE_PATH "${_cesium_package}")
  endif()
  list(PREPEND CMAKE_PREFIX_PATH "${GEOCLOUD_CESIUM_NATIVE_ROOT}")
  find_package(modp_b64 QUIET)
  if(TARGET modp_b64::modp_b64 OR modp_b64_FOUND)
    find_package(cesium-native CONFIG QUIET)
  endif()
  # The main vcpkg install may supply libjpeg without the turbojpeg API used by CesiumImage.
  if(cesium-native_FOUND AND NOT TARGET libjpeg-turbo::turbojpeg AND
      NOT TARGET libjpeg-turbo::turbojpeg-static AND
      EXISTS "${_cesium_vcpkg}/lib/turbojpeg.lib" AND EXISTS "${_cesium_vcpkg}/bin/turbojpeg.dll")
    add_library(libjpeg-turbo::turbojpeg SHARED IMPORTED)
    set_target_properties(libjpeg-turbo::turbojpeg PROPERTIES
      IMPORTED_IMPLIB "${_cesium_vcpkg}/lib/turbojpeg.lib"
      IMPORTED_LOCATION "${_cesium_vcpkg}/bin/turbojpeg.dll")
    if(EXISTS "${_cesium_vcpkg}/debug/lib/turbojpeg.lib" AND EXISTS "${_cesium_vcpkg}/debug/bin/turbojpeg.dll")
      set_target_properties(libjpeg-turbo::turbojpeg PROPERTIES
        IMPORTED_IMPLIB_DEBUG "${_cesium_vcpkg}/debug/lib/turbojpeg.lib"
        IMPORTED_LOCATION_DEBUG "${_cesium_vcpkg}/debug/bin/turbojpeg.dll")
    endif()
  endif()
endif()
set(_cesium_libs "")
if(GEOCLOUD_ENABLE_CESIUM)
foreach(_cesium_name Cesium3DTilesSelection CesiumCurl CesiumRasterOverlays CesiumImage)
  if(TARGET cesium-native::${_cesium_name})
    list(APPEND _cesium_libs cesium-native::${_cesium_name})
  elseif(TARGET ${_cesium_name})
    list(APPEND _cesium_libs ${_cesium_name})
  else()
    message(FATAL_ERROR "Cesium Native target ${_cesium_name} missing. Run scripts/build_cesium_native.ps1 or configure with GEOCLOUD_ENABLE_CESIUM=OFF for model-only builds.")
  endif()
endforeach()
endif()
if(_cesium_libs)
  # Keep Cesium's static libraries apart from the STL exports in datachannel.dll.
  add_library(geocloud_cesium SHARED src/cesium/cesium_globe.cpp src/cesium/cesium_gltf_mesh.cpp)
  target_compile_definitions(geocloud_cesium PUBLIC GEOCLOUD_CESIUM_SHARED=1)
  target_compile_definitions(geocloud_cesium PRIVATE GEOCLOUD_HAS_CESIUM=1)
  target_link_libraries(geocloud_cesium PRIVATE ${_cesium_libs})
  target_compile_features(geocloud_cesium PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(geocloud_cesium PRIVATE /bigobj)
  endif()
  message(STATUS "Cesium Native linked: ${_cesium_libs}")
else()
  add_library(geocloud_cesium STATIC src/cesium/cesium_globe.cpp src/cesium/cesium_gltf_mesh.cpp)
  message(STATUS "Cesium Native not found; globe-live will require a Cesium Native build")
endif()
target_compile_features(geocloud_cesium PRIVATE cxx_std_17)
target_compile_definitions(geocloud_cesium PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(geocloud_cesium PRIVATE vsg::vsg vsgXchange::vsgXchange nlohmann_json::nlohmann_json)
target_link_libraries(geocloud_server PRIVATE geocloud_cesium)

# --- 场景 API 门面库 ---
add_library(geocloud_engine STATIC
  src/engine/geo_cloud_engine.cpp
  src/engine/entity_collection.cpp
  src/engine/render_effects.cpp
  src/engine/plugin_registry.cpp
  src/plugins/demo_dataset_provider.cpp)
target_compile_features(geocloud_engine PUBLIC cxx_std_17)
target_compile_definitions(geocloud_engine PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX VK_USE_PLATFORM_WIN32_KHR)
target_include_directories(geocloud_engine PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
  "${DRACO_BUILD_DIR}")
target_link_libraries(geocloud_engine PUBLIC
  Vulkan::Vulkan
  vsg::vsg vsgXchange::vsgXchange nlohmann_json::nlohmann_json draco::draco
  PRIVATE geocloud_gpu_engine)
if(GEOCLOUD_HAS_AMF)
  target_include_directories(geocloud_engine PUBLIC "${GEOCLOUD_AMF_INCLUDE_DIR}")
endif()
if(GEOCLOUD_HAS_CUDA)
  target_include_directories(geocloud_engine PUBLIC "${NVENC_INCLUDE_DIR}")
  target_link_libraries(geocloud_engine PUBLIC CUDA::cudart CUDA::cuda_driver)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(geocloud_spatial_query_test
    tests/geocloud_spatial_query_test.cpp src/engine/entity_collection.cpp)
  target_compile_features(geocloud_spatial_query_test PRIVATE cxx_std_17)
  target_include_directories(geocloud_spatial_query_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME geocloud_spatial_query_test COMMAND geocloud_spatial_query_test)

  add_executable(geocloud_engine_lifecycle_test tests/geocloud_engine_lifecycle_test.cpp)
  target_link_libraries(geocloud_engine_lifecycle_test PRIVATE geocloud_engine)
  add_test(NAME geocloud_engine_lifecycle_test COMMAND geocloud_engine_lifecycle_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geocloud_cpp_sdk_test tests/geocloud_cpp_sdk_test.cpp)
  target_link_libraries(geocloud_cpp_sdk_test PRIVATE geocloud_engine)
  add_test(NAME geocloud_cpp_sdk_test COMMAND geocloud_cpp_sdk_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geocloud_entity_spatial_test tests/geocloud_entity_spatial_test.cpp)
  target_link_libraries(geocloud_entity_spatial_test PRIVATE geocloud_engine)
  add_test(NAME geocloud_entity_spatial_test COMMAND geocloud_entity_spatial_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geocloud_plugin_effects_test tests/geocloud_plugin_effects_test.cpp)
  target_link_libraries(geocloud_plugin_effects_test PRIVATE geocloud_engine)
  add_test(NAME geocloud_plugin_effects_test COMMAND geocloud_plugin_effects_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(shared_resource_test tests/shared_resource_test.cpp)
  target_compile_features(shared_resource_test PRIVATE cxx_std_17)
  target_include_directories(shared_resource_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(shared_resource_test PRIVATE geocloud_scene_resources)
  add_test(NAME shared_resource_test COMMAND shared_resource_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  set(tileset_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/tests/fixtures/tileset")
  file(MAKE_DIRECTORY "${tileset_fixture_dir}/content")
  configure_file(tests/fixtures/tileset/tileset.json "${tileset_fixture_dir}/tileset.json" COPYONLY)
  foreach(tile IN ITEMS root a b)
    configure_file(assets/demo/models/geo_demo.glb "${tileset_fixture_dir}/content/${tile}.glb" COPYONLY)
  endforeach()

  add_executable(tileset_test tests/tileset_test.cpp)
  target_compile_features(tileset_test PRIVATE cxx_std_17)
  target_compile_definitions(tileset_test PRIVATE GEOCLOUD_TILESET_FIXTURE="${tileset_fixture_dir}/tileset.json")
  target_include_directories(tileset_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(tileset_test PRIVATE geocloud_scene_resources geocloud_tileset_data nlohmann_json::nlohmann_json)
  add_test(NAME tileset_test COMMAND tileset_test)

  add_executable(tileset_draco_test tests/tileset_draco_test.cpp)
  target_compile_features(tileset_draco_test PRIVATE cxx_std_17)
  target_include_directories(tileset_draco_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(tileset_draco_test PRIVATE geocloud_draco)
  add_test(NAME tileset_draco_test COMMAND tileset_draco_test)

  add_executable(frame_demand_test tests/frame_demand_test.cpp)
  target_compile_features(frame_demand_test PRIVATE cxx_std_17)
  target_include_directories(frame_demand_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME frame_demand_test COMMAND frame_demand_test)

  add_executable(live_tiles_test tests/live_tiles_test.cpp)
  target_compile_features(live_tiles_test PRIVATE cxx_std_17)
  target_include_directories(live_tiles_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME live_tiles_test COMMAND live_tiles_test)

  add_executable(travel_select_test tests/travel_select_test.cpp)
  target_compile_features(travel_select_test PRIVATE cxx_std_17)
  target_include_directories(travel_select_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(travel_select_test PRIVATE geocloud_tileset_data)
  add_test(NAME travel_select_test COMMAND travel_select_test)
  set_tests_properties(travel_select_test PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(demand_merge_test tests/demand_merge_test.cpp)
  target_compile_features(demand_merge_test PRIVATE cxx_std_17)
  target_include_directories(demand_merge_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME demand_merge_test COMMAND demand_merge_test)

  find_package(GeographicLib CONFIG REQUIRED)
  add_executable(geo_crs_test tests/geo_crs_test.cpp)
  target_compile_features(geo_crs_test PRIVATE cxx_std_17)
  target_include_directories(geo_crs_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(geo_crs_test PRIVATE GeographicLib::GeographicLib)
  add_test(NAME geo_crs_test COMMAND geo_crs_test)

  add_executable(geo_globe_test tests/geo_globe_test.cpp)
  target_compile_features(geo_globe_test PRIVATE cxx_std_17)
  target_include_directories(geo_globe_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME geo_globe_test COMMAND geo_globe_test)

  add_executable(geo_camera_pick_test tests/geo_camera_pick_test.cpp)
  target_compile_features(geo_camera_pick_test PRIVATE cxx_std_17)
  target_include_directories(geo_camera_pick_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(geo_camera_pick_test PRIVATE geocloud_map_camera)
  add_test(NAME geo_camera_pick_test COMMAND geo_camera_pick_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geo_dc_session_test tests/geo_dc_session_test.cpp)
  target_compile_features(geo_dc_session_test PRIVATE cxx_std_17)
  target_include_directories(geo_dc_session_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(geo_dc_session_test PRIVATE geocloud_map_camera)
  add_test(NAME geo_dc_session_test COMMAND geo_dc_session_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geo_pick_tileset_test tests/geo_pick_tileset_test.cpp)
  target_compile_features(geo_pick_tileset_test PRIVATE cxx_std_17)
  target_include_directories(geo_pick_tileset_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(geo_pick_tileset_test PRIVATE nlohmann_json::nlohmann_json)
  add_test(NAME geo_pick_tileset_test COMMAND geo_pick_tileset_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geo_vector_test tests/geo_vector_test.cpp)
  target_compile_features(geo_vector_test PRIVATE cxx_std_17)
  target_include_directories(geo_vector_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
  target_link_libraries(geo_vector_test PRIVATE nlohmann_json::nlohmann_json vsg::vsg vsgXchange::vsgXchange)
  add_test(NAME geo_vector_test COMMAND geo_vector_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geo_entity_protocol_test tests/geo_entity_protocol_test.cpp src/engine/entity_collection.cpp)
  target_compile_features(geo_entity_protocol_test PRIVATE cxx_std_17)
  target_include_directories(geo_entity_protocol_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
  target_link_libraries(geo_entity_protocol_test PRIVATE nlohmann_json::nlohmann_json)
  add_test(NAME geo_entity_protocol_test COMMAND geo_entity_protocol_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  if(Freetype_FOUND OR TARGET Freetype::Freetype)
    add_executable(geo_label_test tests/geo_label_test.cpp)
    target_compile_features(geo_label_test PRIVATE cxx_std_17)
    target_include_directories(geo_label_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(geo_label_test PRIVATE nlohmann_json::nlohmann_json vsg::vsg vsgXchange::vsgXchange Freetype::Freetype)
    add_test(NAME geo_label_test COMMAND geo_label_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  else()
    message(STATUS "geo_label_test skipped (Freetype not found)")
  endif()

  find_package(PROJ CONFIG)
  if(TARGET PROJ::proj)
    add_executable(geo_proj_test tests/geo_proj_test.cpp)
    target_compile_features(geo_proj_test PRIVATE cxx_std_17)
    target_include_directories(geo_proj_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(geo_proj_test PRIVATE GEOCLOUD_HAS_PROJ=1)
    target_link_libraries(geo_proj_test PRIVATE PROJ::proj)
    add_test(NAME geo_proj_test COMMAND geo_proj_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  elseif(TARGET GDAL::GDAL)
    add_executable(geo_proj_test tests/geo_proj_test.cpp)
    target_compile_features(geo_proj_test PRIVATE cxx_std_17)
    target_include_directories(geo_proj_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(geo_proj_test PRIVATE GEOCLOUD_HAS_PROJ=1)
    target_link_libraries(geo_proj_test PRIVATE GDAL::GDAL)
    add_test(NAME geo_proj_test COMMAND geo_proj_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  else()
    message(STATUS "geo_proj_test skipped (PROJ/GDAL not found)")
  endif()

  add_executable(geo_layer_catalog_test tests/geo_layer_catalog_test.cpp)
  target_compile_features(geo_layer_catalog_test PRIVATE cxx_std_17)
  target_include_directories(geo_layer_catalog_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(geo_layer_catalog_test PRIVATE nlohmann_json::nlohmann_json)
  add_test(NAME geo_layer_catalog_test COMMAND geo_layer_catalog_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(geo_terrain_test tests/geo_terrain_test.cpp)
  target_compile_features(geo_terrain_test PRIVATE cxx_std_17)
  target_include_directories(geo_terrain_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  if(TARGET GDAL::GDAL)
    target_compile_definitions(geo_terrain_test PRIVATE GEOCLOUD_HAS_GDAL=1)
    target_link_libraries(geo_terrain_test PRIVATE GDAL::GDAL)
    add_executable(geo_imagery_test tests/geo_imagery_test.cpp)
    target_compile_features(geo_imagery_test PRIVATE cxx_std_17)
    target_include_directories(geo_imagery_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(geo_imagery_test PRIVATE GEOCLOUD_HAS_GDAL=1)
    target_link_libraries(geo_imagery_test PRIVATE GDAL::GDAL nlohmann_json::nlohmann_json)
    add_test(NAME geo_imagery_test COMMAND geo_imagery_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_executable(geo_tile_imagery_test tests/geo_tile_imagery_test.cpp src/imagery/stb_image_impl.cpp)
    target_compile_features(geo_tile_imagery_test PRIVATE cxx_std_17)
    target_include_directories(geo_tile_imagery_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(geo_tile_imagery_test PRIVATE GEOCLOUD_HAS_GDAL=1)
    target_link_libraries(geo_tile_imagery_test PRIVATE GDAL::GDAL)
    if(WIN32)
      target_link_libraries(geo_tile_imagery_test PRIVATE winhttp)
    endif()
    add_test(NAME geo_tile_imagery_test COMMAND geo_tile_imagery_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_executable(geo_ogr_test tests/geo_ogr_test.cpp)
    target_compile_features(geo_ogr_test PRIVATE cxx_std_17)
    target_include_directories(geo_ogr_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(geo_ogr_test PRIVATE GEOCLOUD_HAS_GDAL=1)
    target_link_libraries(geo_ogr_test PRIVATE GDAL::GDAL nlohmann_json::nlohmann_json)
    add_test(NAME geo_ogr_test COMMAND geo_ogr_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
  add_test(NAME geo_terrain_test COMMAND geo_terrain_test WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_executable(pipeline_worker_test tests/pipeline_worker_test.cpp)
  target_compile_features(pipeline_worker_test PRIVATE cxx_std_17)
  add_test(NAME pipeline_worker_test COMMAND pipeline_worker_test)

  add_executable(h264_utils_test tests/h264_utils_test.cpp)
  target_compile_features(h264_utils_test PRIVATE cxx_std_17)
  add_test(NAME h264_utils_test COMMAND h264_utils_test)

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME geocloud_api_test COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/geocloud_api_test.py")
  add_test(NAME geocloud_runtime_test COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/geocloud_runtime_test.py")
  endif()
endif()
