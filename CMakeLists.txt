cmake_minimum_required(VERSION 3.28)
project(hazar VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(HAZAR_CORE_SOURCES
    src/value.cpp
    src/vm.cpp
    src/vm/builtins.cpp
    src/vm/eval.cpp
    src/cst.cpp
    src/hash_reader.cpp
    src/utf8.cpp
    src/unicode.cpp
)

add_library(hazar ${HAZAR_CORE_SOURCES})

target_sources(hazar PRIVATE
    src/backend.cpp
    src/backend/html.cpp
    src/pipeline.cpp
)

target_include_directories(hazar PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(hazar PUBLIC cxx_std_23)

if(NOT EMSCRIPTEN)
    find_package(ICU COMPONENTS uc REQUIRED)
    target_compile_definitions(hazar PRIVATE HAZAR_USE_ICU)
    target_link_libraries(hazar PRIVATE ICU::uc)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(hazar PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

if(EMSCRIPTEN)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/editor/src/generated")
    add_executable(hazar_cst_wasm
        ${HAZAR_CORE_SOURCES}
        src/wasm/cst_api.cpp
    )
    target_include_directories(hazar_cst_wasm PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features(hazar_cst_wasm PRIVATE cxx_std_23)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(hazar_cst_wasm PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()
    set_target_properties(hazar_cst_wasm PROPERTIES
        OUTPUT_NAME "hazar-cst"
        SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/editor/src/generated"
    )
    target_link_options(hazar_cst_wasm PRIVATE
        -sMODULARIZE=1
        -sEXPORT_ES6=1
        -sEXPORT_NAME=createHazarCstModule
        -sENVIRONMENT=web
        -sALLOW_MEMORY_GROWTH=1
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,UTF8ToString,lengthBytesUTF8,HEAPU8
        -sEXPORTED_FUNCTIONS=_malloc,_free
    )
endif()

if(NOT EMSCRIPTEN)
    add_executable(hazarc src/cli.cpp)
    target_link_libraries(hazarc PRIVATE hazar)
    target_compile_features(hazarc PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(hazarc PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    enable_testing()

    add_executable(reader_tests test/reader.cpp)
    target_link_libraries(reader_tests PRIVATE hazar)
    target_compile_features(reader_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(reader_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME reader
        COMMAND reader_tests ${CMAKE_CURRENT_SOURCE_DIR}/test/reader_cases
    )

    add_executable(utf8_tests test/utf8.cpp)
    target_link_libraries(utf8_tests PRIVATE hazar)
    target_compile_features(utf8_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(utf8_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME utf8
        COMMAND utf8_tests
    )

    add_executable(generate_unicode_tables tools/generate_unicode_tables.cpp)
    target_link_libraries(generate_unicode_tables PRIVATE ICU::uc)
    target_compile_features(generate_unicode_tables PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(generate_unicode_tables PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_executable(eval_tests test/eval.cpp)
    target_link_libraries(eval_tests PRIVATE hazar)
    target_compile_features(eval_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(eval_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME eval
        COMMAND eval_tests ${CMAKE_CURRENT_SOURCE_DIR}/test/eval_cases
    )

    add_executable(macro_tests test/macro.cpp)
    target_link_libraries(macro_tests PRIVATE hazar)
    target_compile_features(macro_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(macro_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME macro
        COMMAND macro_tests
    )

    add_executable(gc_tests test/gc.cpp)
    target_link_libraries(gc_tests PRIVATE hazar)
    target_compile_features(gc_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gc_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME gc
        COMMAND gc_tests ${CMAKE_CURRENT_SOURCE_DIR}/test/eval_cases ${CMAKE_CURRENT_SOURCE_DIR}/test/reader_cases
    )

    add_executable(cst_tests test/cst.cpp)
    target_link_libraries(cst_tests PRIVATE hazar)
    target_compile_features(cst_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(cst_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME cst
        COMMAND cst_tests ${CMAKE_CURRENT_SOURCE_DIR}/test/cst_cases
    )

    add_executable(backend_tests test/backend.cpp)
    target_link_libraries(backend_tests PRIVATE hazar)
    target_compile_features(backend_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(backend_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME backend
        COMMAND backend_tests
    )

    add_executable(pipeline_tests test/pipeline.cpp)
    target_link_libraries(pipeline_tests PRIVATE hazar)
    target_compile_features(pipeline_tests PRIVATE cxx_std_23)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pipeline_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(
        NAME pipeline
        COMMAND pipeline_tests
    )
endif()
