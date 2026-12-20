cmake_minimum_required(VERSION 3.20)

project(
    homework
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_VERBOSE_MAKEFILE ON)

# Point CMake to your custom Boost installation
# Use CMAKE_PREFIX_PATH or BOOST_ROOT as hints for find_package
set(BOOST_ROOT "$ENV{HOME}/Toolbox/boost_1_90_0")
set(Boost_USE_STATIC_LIBS ON)
set(Boost_NO_SYSTEM_PATHS ON) # Prevent using older system-wide Boost


set(CXXOPT_INCLUDE_PATH             "$ENV{HOME}/Toolbox/cxxopts")
set(HDR_HIST_INCLUDE_PATH           "$ENV{HOME}/Toolbox/HdrHistogram_c/install/include")
set(HDR_HIST_LIB_PATH               "$ENV{HOME}/Toolbox/HdrHistogram_c/install/lib64")
set(AERON_C_CLIENT_INCLUDE_PATH     "$ENV{HOME}/Toolbox/aeron.1.49/aeron/aeron-client/src/main/c")
set(AERON_CPP_CLIENT_INCLUDE_PATH   "$ENV{HOME}/Toolbox/aeron.1.49/aeron/aeron-client/src/main/cpp")
set(RAPID_YAML_INCLUDE_PATH         "$ENV{HOME}/Toolbox/rapidyaml/src" "$ENV{HOME}/Toolbox/rapidyaml/ext/c4core.src")
set(RAPID_YAML_LIB_PATH             "$ENV{HOME}/Toolbox//rapidyaml/build/release")



set(ASAN_CXX_FLAGS "-fsanitize=address -fno-omit-frame-pointer")
set(ASAN_LINKER_FLAGS "-fsanitize=address")

# Find Boost (Add COMPONENTS like 'system' or 'filesystem' if needed)
find_package(Boost 1.90.0 REQUIRED)


include_directories(
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)

# Make Boost available to all subdirectories
# For header-only parts of Boost:
include_directories(SYSTEM ${Boost_INCLUDE_DIRS})

enable_testing()
add_subdirectory(src)
add_subdirectory(test)

