# Geometry Nodes のコアを Windows 以外でもビルドして検証する。エンジン本体のビルドには使わない
cmake_minimum_required(VERSION 3.22)
project(GeometryNodesTools CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(JSONCPP ${ROOT}/External/RTXNS/external/donut/thirdparty/jsoncpp)
find_package(Threads REQUIRED)

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS ${ROOT}/source/geometrynodes/*.cpp)
add_library(geometrynodes STATIC ${CORE_SOURCES}
  ${JSONCPP}/src/lib_json/json_reader.cpp ${JSONCPP}/src/lib_json/json_value.cpp ${JSONCPP}/src/lib_json/json_writer.cpp)
target_include_directories(geometrynodes PUBLIC ${ROOT}/source/geometrynodes ${JSONCPP}/include PRIVATE ${JSONCPP}/src/lib_json)
target_compile_options(geometrynodes PRIVATE -Wall -Wextra)
target_link_libraries(geometrynodes PUBLIC Threads::Threads)
target_precompile_headers(geometrynodes PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${ROOT}/source/geometrynodes/nodehelpers.h>)

add_executable(geometry_nodes_test geometry_nodes_test.cpp)
target_link_libraries(geometry_nodes_test geometrynodes)
add_executable(geometry_nodes_bench geometry_nodes_bench.cpp)
target_link_libraries(geometry_nodes_bench geometrynodes)
add_executable(noise_batch_test noise_batch_test.cpp)

# Vulkan があれば GPU 版の検証とプレビューも作る
find_package(Vulkan)
find_package(ZLIB)
if(Vulkan_FOUND AND ZLIB_FOUND)
  add_custom_target(geometry_nodes_shaders ALL
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/compile_shaders.py ${CMAKE_BINARY_DIR}/spv)
  add_library(geometrynodes_vulkan STATIC vulkandevice.cpp)
  target_link_libraries(geometrynodes_vulkan PUBLIC geometrynodes Vulkan::Vulkan ZLIB::ZLIB)
  add_executable(geometry_nodes_gpu_test geometry_nodes_gpu_test.cpp)
  target_link_libraries(geometry_nodes_gpu_test geometrynodes_vulkan)
endif()
if(TARGET geometrynodes_vulkan)
  add_executable(geometry_nodes_render geometry_nodes_render.cpp samplegraphs.cpp previewrenderer.cpp)
  target_link_libraries(geometry_nodes_render geometrynodes_vulkan)
endif()
if(TARGET geometrynodes_vulkan)
  set(IMGUI ${ROOT}/External/ImGUI)
  add_library(imgui_core STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp)
  target_include_directories(imgui_core PUBLIC ${IMGUI})
  add_executable(geometry_nodes_studio geometry_nodes_studio.cpp samplegraphs.cpp previewrenderer.cpp
    ${ROOT}/source/editor/geometrynodeeditor.cpp ${ROOT}/source/editor/geometrynodecanvas.cpp ${ROOT}/source/editor/geometrynodepanels.cpp)
  target_compile_definitions(geometry_nodes_studio PRIVATE GEO_TOOL_IMGUI)
  target_link_libraries(geometry_nodes_studio geometrynodes_vulkan imgui_core)
endif()
if(TARGET imgui_core)
  set(JSONCPP ${ROOT}/External/RTXNS/external/donut/thirdparty/jsoncpp)
  add_executable(editor_ui_preview editor_ui_preview.cpp samplegraphs.cpp previewrenderer.cpp
    ${ROOT}/source/editor/editorworkspace.cpp ${ROOT}/source/editor/editorpreferences.cpp
    ${ROOT}/source/editor/profilerview.cpp ${ROOT}/source/editor/rendergraphview.cpp
    ${ROOT}/source/editor/geometrynodeeditor.cpp ${ROOT}/source/editor/geometrynodecanvas.cpp ${ROOT}/source/editor/geometrynodepanels.cpp
    ${JSONCPP}/src/lib_json/json_reader.cpp ${JSONCPP}/src/lib_json/json_value.cpp ${JSONCPP}/src/lib_json/json_writer.cpp)
  target_include_directories(editor_ui_preview PRIVATE editor_stub ${ROOT}/source/rendering ${ROOT}/source/assets ${ROOT}/source/editor ${JSONCPP}/include ${JSONCPP}/src/lib_json)
  target_compile_definitions(editor_ui_preview PRIVATE GEO_TOOL_IMGUI)
  target_link_libraries(editor_ui_preview geometrynodes_vulkan imgui_core)
endif()
