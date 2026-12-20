cmake_minimum_required(VERSION 3.28)
project(hazar VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hazar
    src/value.cpp
    src/vm.cpp
    src/reader.cpp
)

target_include_directories(hazar PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(hazar PUBLIC cxx_std_23)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(hazar PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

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
