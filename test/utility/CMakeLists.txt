# test/utility/CMakeLists.txt
# UtilityTest: Boost.Test (header-only, included variant) unit tests for hw::utility

add_executable(UtilityTest
    UtilityTest.cpp
    DListTest.cpp
    TestAllocator.cpp
    TestHashTableTrivial.cpp
)

target_include_directories(UtilityTest PRIVATE
    ${PROJECT_SOURCE_DIR}/include
)

target_compile_options(UtilityTest PRIVATE -Wall -Wextra -fsanitize=address -fno-omit-frame-pointer)
target_link_options(UtilityTest PRIVATE -fsanitize=address)

add_test(NAME UtilityTest COMMAND UtilityTest)
