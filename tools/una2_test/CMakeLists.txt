cmake_minimum_required(VERSION 3.10)
project(una2_test CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(test_una2
  test_una2.cpp
  ../../source/scripting/una2/una2.cpp)

enable_testing()
add_test(NAME una2_unit COMMAND test_una2)
add_test(NAME una2_sample COMMAND test_una2 ${CMAKE_CURRENT_SOURCE_DIR}/../../source/scripting/una2/samples/enemy.una2)
