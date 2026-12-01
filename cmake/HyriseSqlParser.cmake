include(FetchContent)
find_package(BISON 3.0 REQUIRED)
find_package(FLEX 2.6 REQUIRED)
find_package(Git REQUIRED)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Keep the download pristine. Apply our small patch only to a build-local copy.
set(hyrise_revision ccd3f68b50bb2b96ce69afa7b956b3bd826643cc)
FetchContent_Declare(hyrise
    URL https://codeload.github.com/hyrise/sql-parser/tar.gz/${hyrise_revision}
    URL_HASH SHA256=23431daabf893b35f0da756a49f4a6fadbb6367269cebfde67d8ea62aea9c0cd
)
FetchContent_MakeAvailable(hyrise)
set(hyrise_patched "${CMAKE_CURRENT_BINARY_DIR}/third_party/hyrise")
set(hyrise_patch "${PROJECT_SOURCE_DIR}/third_party/hyrise/sql-parser.patch")
file(SHA256 "${hyrise_patch}" patch_hash)
set(patch_stamp "${hyrise_patched}/applied-patch.stamp")
set(patch_identity "${hyrise_revision}:${patch_hash}")
set(previous_patch "")
if(EXISTS "${patch_stamp}")
    file(READ "${patch_stamp}" previous_patch)
endif()
if(NOT previous_patch STREQUAL patch_identity)
    file(MAKE_DIRECTORY "${hyrise_patched}")
    file(COPY "${hyrise_SOURCE_DIR}/src" "${hyrise_SOURCE_DIR}/LICENSE"
         DESTINATION "${hyrise_patched}")
    # Otherwise Git can discover this project's repository and silently skip
    # paths below an ignored build/ directory instead of patching the copy.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}/third_party"
        "${GIT_EXECUTABLE}" apply "${hyrise_patch}"
        WORKING_DIRECTORY "${hyrise_patched}"
        RESULT_VARIABLE patch_result ERROR_VARIABLE patch_error)
    if(NOT patch_result EQUAL 0)
        message(FATAL_ERROR "Cannot apply the Hyrise patch: ${patch_error}")
    endif()
    file(WRITE "${patch_stamp}" "${patch_identity}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${hyrise_patch}")

BISON_TARGET(HyriseParser "${hyrise_patched}/src/parser/bison_parser.y"
    "${hyrise_patched}/src/parser/bison_parser.cpp"
    DEFINES_FILE "${hyrise_patched}/src/parser/bison_parser.h")
# Upstream's lexer declares relative output names, so run it in this directory.
set(hyrise_lexer_outputs "${hyrise_patched}/src/parser/flex_lexer.cpp"
    "${hyrise_patched}/src/parser/flex_lexer.h")
add_custom_command(OUTPUT ${hyrise_lexer_outputs}
    COMMAND "${FLEX_EXECUTABLE}" flex_lexer.l
    WORKING_DIRECTORY "${hyrise_patched}/src/parser"
    DEPENDS "${hyrise_patched}/src/parser/flex_lexer.l" ${BISON_HyriseParser_OUTPUTS}
    VERBATIM)

add_library(hyrise_sql_parser STATIC
    "${hyrise_patched}/src/SQLParser.cpp"
    "${hyrise_patched}/src/SQLParserResult.cpp"
    "${hyrise_patched}/src/sql/CreateStatement.cpp"
    "${hyrise_patched}/src/sql/Expr.cpp"
    "${hyrise_patched}/src/sql/PrepareStatement.cpp"
    "${hyrise_patched}/src/sql/SQLStatement.cpp"
    "${hyrise_patched}/src/sql/statements.cpp"
    ${BISON_HyriseParser_OUTPUTS} ${hyrise_lexer_outputs}
)
target_include_directories(hyrise_sql_parser SYSTEM PUBLIC "${hyrise_patched}/src")
set_target_properties(hyrise_sql_parser PROPERTIES CXX_STANDARD 17)
# GCC can misdiagnose Bison's guarded stack relocation as freeing a local array.
set_source_files_properties(${BISON_HyriseParser_OUTPUT_SOURCE} PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>")
