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
