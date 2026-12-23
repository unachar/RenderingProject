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
