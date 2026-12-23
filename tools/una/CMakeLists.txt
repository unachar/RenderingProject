# Builds and runs the UNA compiler and VM without the engine or Windows.
#   cmake -S tools/una -B build/una -G Ninja && cmake --build build/una && ctest --test-dir build/una
# DirectXMath (MIT) is fetched for tests only. Point DIRECTXMATH_INC at an existing copy to work offline.
cmake_minimum_required(VERSION 3.20)
project(una_tools CXX)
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
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(SCRIPTING ${ROOT}/source/scripting)
add_library(una STATIC
  ${SCRIPTING}/unaapi.cpp ${SCRIPTING}/unalexer.cpp ${SCRIPTING}/unacompiler.cpp
  ${SCRIPTING}/unavm.cpp ${SCRIPTING}/unavalues.cpp
  ${SCRIPTING}/unablueprint.cpp ${SCRIPTING}/unablueprintcodegen.cpp stub/services.cpp)
# stub/ comes first: it replaces pch.h, windows.h and the ECS headers.
target_include_directories(una PUBLIC stub ${CMAKE_CURRENT_SOURCE_DIR} ${ROOT}/source ${ROOT}/source/ecs)
target_include_directories(una SYSTEM PUBLIC ${DIRECTXMATH_INC})
target_compile_options(una PUBLIC -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers)
target_link_libraries(una PUBLIC Threads::Threads)

enable_testing()
foreach(test language_test blueprint_test editing_test)
  add_executable(${test} ${test}.cpp)
  target_link_libraries(${test} PRIVATE una)
  add_test(NAME ${test} COMMAND ${test})
endforeach()

target_compile_definitions(language_test PRIVATE UNA_LANGUAGE_REFERENCE="${ROOT}/Data/Docs/una/language.md")

# The language server used by the Visual Studio extension, driven over stdio by the Python tests.
set(SERVER ${ROOT}/tools/UnaLanguage/Server)
add_executable(una_language_server ${SERVER}/main.cpp ${SERVER}/json.cpp ${SERVER}/unalanguagefeatures.cpp)
target_link_libraries(una_language_server PRIVATE una)
target_include_directories(una_language_server PRIVATE ${SCRIPTING})
target_compile_options(una_language_server PRIVATE -w)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  foreach(test test_una_lsp_diagnostics test_una_lsp_symbols)
    add_test(NAME ${test} COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/${test}.py $<TARGET_FILE:una_language_server>)
  endforeach()
endif()

# Older standalone tests of the same sources. They were written for MSVC, so warnings are off.
foreach(test una_compiler_functions_test una_vm_stack_test una_script_batch_test una_blueprint_codegen_test
             una_codespace_test una_navigation_test una_editor_line_index_test
             una_matter_node_test)
  add_executable(${test} ../${test}.cpp)
  target_link_libraries(${test} PRIVATE una)
  target_compile_options(${test} PRIVATE -w)
  add_test(NAME ${test} COMMAND ${test} WORKING_DIRECTORY ${ROOT})
endforeach()

# The real Code Space and Blueprint windows, drawn offscreen with Vulkan and driven by synthetic input.
find_package(Vulkan)
find_package(ZLIB)
set(GEO ${ROOT}/tools/geometry_nodes)
if(Vulkan_FOUND AND ZLIB_FOUND)
  set(EDITOR ${ROOT}/source/editor)
  set(IMGUI ${ROOT}/External/ImGUI)
  set(NODE_EDITOR ${ROOT}/External/imgui-node-editor)
  set(JSONCPP ${ROOT}/External/RTXNS/external/donut/thirdparty/jsoncpp)
  # Compiled from copies so that "imguimanager.h" and similar engine headers resolve to editor_stub/.
  foreach(window unacodespacewindow unablueprintwindow editorpreferences editorworkspace)
    configure_file(${EDITOR}/${window}.cpp ${CMAKE_BINARY_DIR}/windows/${window}.cpp COPYONLY)
    list(APPEND WINDOWS ${CMAKE_BINARY_DIR}/windows/${window}.cpp)
  endforeach()
  file(GLOB GEOMETRY_CORE ${ROOT}/source/geometrynodes/*.cpp)
  add_library(una_preview_support STATIC ${GEOMETRY_CORE} ${GEO}/vulkandevice.cpp ${GEO}/previewrenderer.cpp
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${JSONCPP}/src/lib_json/json_reader.cpp ${JSONCPP}/src/lib_json/json_value.cpp ${JSONCPP}/src/lib_json/json_writer.cpp)
  target_include_directories(una_preview_support PUBLIC ${ROOT}/source/geometrynodes ${GEO} ${IMGUI} ${JSONCPP}/include)
  target_compile_definitions(una_preview_support PRIVATE GEO_TOOL_IMGUI)
  target_compile_options(una_preview_support PRIVATE -w)
  target_link_libraries(una_preview_support PUBLIC Vulkan::Vulkan ZLIB::ZLIB Threads::Threads)
  add_executable(script_ui_test script_ui_test.cpp ${WINDOWS}
    ${NODE_EDITOR}/imgui_node_editor.cpp ${NODE_EDITOR}/imgui_node_editor_api.cpp ${NODE_EDITOR}/imgui_canvas.cpp
    ${NODE_EDITOR}/crude_json.cpp)
  target_include_directories(script_ui_test BEFORE PRIVATE editor_stub ${EDITOR} ${ROOT}/source/assets)
  target_compile_definitions(script_ui_test PRIVATE GEO_TOOL_IMGUI UNA_EDITOR_STUB)
  target_compile_options(script_ui_test PRIVATE -w -O1 -g0) # the windows are large
  target_link_libraries(script_ui_test PRIVATE una una_preview_support)
  file(GLOB PREVIEW_SHADERS ${GEO}/*.hlsl ${ROOT}/shader/hlsl/GeometryNodes*)
  add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/spv/stamp
    COMMAND python3 ${GEO}/compile_shaders.py ${CMAKE_BINARY_DIR}/spv
    COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/spv/stamp
    DEPENDS ${PREVIEW_SHADERS} ${GEO}/compile_shaders.py)
  add_custom_target(una_preview_shaders DEPENDS ${CMAKE_BINARY_DIR}/spv/stamp)
  add_dependencies(script_ui_test una_preview_shaders)
endif()
