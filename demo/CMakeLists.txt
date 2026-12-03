cmake_minimum_required(VERSION 3.16)

project(vrdb_live_demo LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Build the database and its SQL frontend from the parent directory, unchanged.
set(VRDB_ENABLE_SQL ON CACHE BOOL "Build the optional Hyrise SQL frontend" FORCE)
add_subdirectory(.. vrdb)

add_executable(vrdb_sql_trace sql_trace.cpp ast.cpp)
target_link_libraries(vrdb_sql_trace PRIVATE vrdb_sql hyrise_sql_parser)

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME demo COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test_demo.py
    $<TARGET_FILE:vrdb_sql_trace>)
set_tests_properties(demo PROPERTIES TIMEOUT 60)
