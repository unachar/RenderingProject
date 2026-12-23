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
