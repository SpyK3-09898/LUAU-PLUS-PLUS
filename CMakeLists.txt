
cmake_minimum_required(VERSION 3.16)

project(Luau++ LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

file(GLOB_RECURSE SOURCES
    CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/source/*.cpp"
)

add_executable(Luau++ ${SOURCES})
target_include_directories(Luau++ PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
)

set_target_properties(Luau++ PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/dist/bin"
)
