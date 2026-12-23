# Tests Niagara and the material graph without the engine or Windows.
#   cmake -S tools/effects -B build/effects -G Ninja && cmake --build build/effects && ctest --test-dir build/effects
# The GPU backend's generated HLSL is compiled with glslang and run on Vulkan (lavapipe is enough).
# DirectXMath (MIT) is fetched for tests only. Point DIRECTXMATH_INC at an existing copy to work offline.
cmake_minimum_required(VERSION 3.20)
project(effects_tools CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(DIRECTXMATH_INC "" CACHE PATH "Folder that contains DirectXMath.h")
if(NOT DIRECTXMATH_INC)
  include(FetchContent)
  FetchContent_Declare(directxmath
    GIT_REPOSITORY https://github.com/microsoft/DirectXMath.git
    GIT_TAG 5618277fa077ab65c60bb677c0275bbccd95914d)
  FetchContent_GetProperties(directxmath)
  if(NOT directxmath_POPULATED)
    FetchContent_Populate(directxmath)
  endif()
  set(DIRECTXMATH_INC ${directxmath_SOURCE_DIR}/Inc)
endif()

find_package(Threads REQUIRED)
find_package(Vulkan REQUIRED)
find_package(ZLIB REQUIRED)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(ASSETS ${ROOT}/source/assets)
set(EFFECTS ${ROOT}/source/effects)
set(GEO ${ROOT}/tools/geometry_nodes)
set(JSONCPP ${ROOT}/External/RTXNS/external/donut/thirdparty/jsoncpp)

add_library(effects STATIC
  ${ASSETS}/materialasset.cpp ${ASSETS}/materialgraph.cpp ${ASSETS}/materialgraphevaluator.cpp ${ASSETS}/materialgraphcompiler.cpp
  ${EFFECTS}/niagara.cpp ${EFFECTS}/niagaragpugraph.cpp)
# stub/ comes first: it replaces pch.h and windows.h.
target_include_directories(effects PUBLIC stub ${ROOT}/tools/una/stub ${ROOT}/source ${ASSETS} ${EFFECTS})
target_include_directories(effects SYSTEM PUBLIC ${DIRECTXMATH_INC} ${JSONCPP}/include)
target_compile_options(effects PRIVATE -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers)
target_link_libraries(effects PUBLIC Threads::Threads)

file(GLOB GEOMETRY_CORE ${ROOT}/source/geometrynodes/*.cpp)
add_library(effects_support STATIC ${GEOMETRY_CORE} ${GEO}/vulkandevice.cpp
  ${JSONCPP}/src/lib_json/json_reader.cpp ${JSONCPP}/src/lib_json/json_value.cpp ${JSONCPP}/src/lib_json/json_writer.cpp)
target_include_directories(effects_support PUBLIC ${ROOT}/source/geometrynodes ${GEO} ${JSONCPP}/include)
target_compile_options(effects_support PRIVATE -w)
target_link_libraries(effects_support PUBLIC Vulkan::Vulkan ZLIB::ZLIB Threads::Threads)

enable_testing()
add_executable(niagara_test niagara_test.cpp vulkanbackend.cpp)
target_link_libraries(niagara_test PRIVATE effects effects_support)
add_test(NAME niagara_test COMMAND niagara_test ${CMAKE_BINARY_DIR}/shaders)

# Every material graph node on the CPU, in the runtime program interpreter and as generated HLSL.
add_library(effects_procedural STATIC ${ROOT}/source/procedural/proceduralstudio.cpp)
target_link_libraries(effects_procedural PUBLIC effects)
target_compile_options(effects_procedural PRIVATE -w)
add_executable(material_test material_test.cpp)
target_compile_definitions(material_test PRIVATE EFFECTS_ROOT="${ROOT}" EFFECTS_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(material_test PRIVATE effects effects_procedural effects effects_support)
add_test(NAME material_test COMMAND material_test ${CMAKE_BINARY_DIR}/shaders)

# Older standalone tests of the same sources. They were written for MSVC, so warnings are off.
foreach(test material_graph_lowering_test material_layer_test material_vm_register_test material_graph_pin_index_test
             material_graph_priority_test material_evaluator_return_test niagara_matter_test)
  add_executable(${test} ../${test}.cpp)
  target_link_libraries(${test} PRIVATE effects effects_procedural effects effects_support)
  target_compile_options(${test} PRIVATE -w)
  add_test(NAME ${test} COMMAND ${test} WORKING_DIRECTORY ${ROOT})
endforeach()

# The Niagara module graph editor, drawn offscreen and driven by synthetic input.
set(EDITOR ${ROOT}/source/editor)
set(IMGUI ${ROOT}/External/ImGUI)
set(NODE_EDITOR ${ROOT}/External/imgui-node-editor)
file(GLOB VECTOR_ICONS ${EDITOR}/vectoricons.cpp)
add_executable(niagara_ui_test niagara_ui_test.cpp vulkanbackend.cpp ${EDITOR}/niagaragraph.cpp ${VECTOR_ICONS}
  ${GEO}/previewrenderer.cpp ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
  ${NODE_EDITOR}/imgui_node_editor.cpp ${NODE_EDITOR}/imgui_node_editor_api.cpp ${NODE_EDITOR}/imgui_canvas.cpp
  ${NODE_EDITOR}/crude_json.cpp)
target_include_directories(niagara_ui_test PRIVATE ${EDITOR} ${IMGUI})
target_compile_definitions(niagara_ui_test PRIVATE GEO_TOOL_IMGUI)
target_compile_options(niagara_ui_test PRIVATE -w -O1 -g0)
target_link_libraries(niagara_ui_test PRIVATE effects effects_support)
file(GLOB PREVIEW_SHADERS ${GEO}/*.hlsl ${ROOT}/shader/hlsl/GeometryNodes*)
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/spv/stamp
  COMMAND python3 ${GEO}/compile_shaders.py ${CMAKE_BINARY_DIR}/spv
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/spv/stamp
  DEPENDS ${PREVIEW_SHADERS} ${GEO}/compile_shaders.py)
add_custom_target(effects_preview_shaders DEPENDS ${CMAKE_BINARY_DIR}/spv/stamp)
add_dependencies(niagara_ui_test effects_preview_shaders)
add_test(NAME niagara_ui_test COMMAND niagara_ui_test ${CMAKE_BINARY_DIR}/spv)
