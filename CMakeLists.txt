cmake_minimum_required(VERSION 3.16)

project(vector_relational_db VERSION 0.1.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hnswlib_headers INTERFACE)
target_include_directories(hnswlib_headers SYSTEM INTERFACE
    ${PROJECT_SOURCE_DIR}/third_party/hnswlib)

add_library(vrdb
    src/db/database_manager.cpp
    src/db/catalog.cpp
    src/db/index_manager.cpp
    src/db/errors.cpp
    src/query/predicate.cpp
    src/types/data_type.cpp
    src/types/cell.cpp
    src/types/column.cpp
    src/types/schema.cpp
    src/types/row.cpp
    src/storage/serialization.cpp
    src/storage/csv_format.cpp
    src/storage/index_format.cpp
    src/storage/page.cpp
    src/storage/file_storage_engine.cpp
    src/query/executor.cpp
    src/query/nearest_neighbor.cpp
    src/query/join.cpp
    src/vector/distance.cpp
    src/vector/index.cpp
)

target_include_directories(vrdb
    PUBLIC
        ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(vrdb PUBLIC Threads::Threads)
target_link_libraries(vrdb PRIVATE hnswlib_headers)

add_executable(vrdb_demo src/main.cpp)
target_link_libraries(vrdb_demo PRIVATE vrdb)

add_executable(vrdb_cli src/cli.cpp)
target_link_libraries(vrdb_cli PRIVATE vrdb)

option(VRDB_ENABLE_SQL "Build the optional Hyrise SQL frontend" OFF)
if(VRDB_ENABLE_SQL)
    include(cmake/HyriseSqlParser.cmake)
    add_library(vrdb_sql src/sql/frontend.cpp src/sql/translate.cpp src/sql/ast.cpp)
    target_link_libraries(vrdb_sql PUBLIC vrdb PRIVATE hyrise_sql_parser)
    target_link_libraries(vrdb_cli PRIVATE vrdb_sql)
    target_compile_definitions(vrdb_cli PRIVATE VRDB_ENABLE_SQL)
    add_executable(vrdb_sql_trace tools/sql_trace.cpp)
    target_link_libraries(vrdb_sql_trace PRIVATE vrdb_sql)
endif()

add_executable(vrdb_query_benchmark benchmarks/query_benchmark.cpp)
target_link_libraries(vrdb_query_benchmark PRIVATE vrdb)

add_executable(vrdb_hnsw_benchmark benchmarks/hnsw_benchmark.cpp)
target_link_libraries(vrdb_hnsw_benchmark PRIVATE vrdb)
if(WIN32)
    target_link_libraries(vrdb_hnsw_benchmark PRIVATE psapi)
endif()

enable_testing()

foreach(test_name vector_index nearest_neighbor hnsw_recall null storage catalog
                  csv_format database_ownership predicates join varied_tables distance
                  schema cell row page)
    add_executable(test_${test_name} tests/test_${test_name}.cpp)
    target_link_libraries(test_${test_name} PRIVATE vrdb)
    add_test(NAME ${test_name} COMMAND test_${test_name})
endforeach()
set_tests_properties(hnsw_recall PROPERTIES TIMEOUT 300)

if(VRDB_ENABLE_SQL)
    add_executable(test_sql tests/test_sql.cpp)
    target_link_libraries(test_sql PRIVATE vrdb_sql)
    add_test(NAME sql COMMAND test_sql "${CMAKE_CURRENT_BINARY_DIR}/sql_test_database")
endif()

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    if(VRDB_ENABLE_SQL)
        add_test(NAME sql_cli COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/test_sql_cli.py
            $<TARGET_FILE:vrdb_cli> $<TARGET_FILE:vrdb_sql_trace>)
        set_tests_properties(sql_cli PROPERTIES TIMEOUT 60)
    endif()
    add_test(
        NAME null_cli
        COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/test_null_cli.py
            $<TARGET_FILE:vrdb_cli>
    )
    add_test(
        NAME generator
        COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/test_generate_database.py
            $<TARGET_FILE:vrdb_cli>
    )
endif()

add_test(
    NAME cli
    COMMAND ${CMAKE_COMMAND}
        -DCLI=$<TARGET_FILE:vrdb_cli>
        -DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli_test_database
        -P ${PROJECT_SOURCE_DIR}/tests/test_cli.cmake
)
