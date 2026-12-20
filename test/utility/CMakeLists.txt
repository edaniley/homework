# Enable Address Sanitizer
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${ASAN_CXX_FLAGS}")
set(CMAKE_LINKER_FLAGS "${CMAKE_LINKER_FLAGS} ${ASAN_LINKER_FLAGS}")

# Find Boost
find_package(Boost REQUIRED COMPONENTS unit_test_framework thread)

add_executable(UtilitiesTest
    Utilities.Test.cpp
    Buffer.Test.cpp
    DList.Test.cpp
    HashArray.Test.cpp
    HashTable.Test.cpp
    KeyBuilder.Test.cpp
    Numeric.Test.cpp
    Text.Test.cpp
    Price.Test.cpp
    Yaml.Test.cpp
)

#Defining BOOST_TEST_DYN_LINK configures Boost.Test to link against its shared (dynamic) library
# target_compile_definitions(
#     UtilitiesTest
#     PRIVATE
#     BOOST_TEST_DYN_LINK
# )

target_include_directories(UtilitiesTest
  PRIVATE
  ${RAPID_YAML_INCLUDE_PATH}
  ${CXXOPT_INCLUDE_PATH}
)
target_link_directories(UtilitiesTest PRIVATE ${RAPID_YAML_LIB_PATH})

target_link_libraries(UtilitiesTest
    PRIVATE
    pthread
    rt
    Boost::unit_test_framework
    Boost::thread
    -fsanitize=address
    ryml
)

add_test(NAME UtilitiesTest COMMAND UtilitiesTest)
