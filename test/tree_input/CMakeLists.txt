add_executable(TreeInputTest
  TreeInputTest.cpp
  ${REPO_ROOT}/lib/TreeInput/TreeInput.cpp
)
target_include_directories(TreeInputTest PRIVATE ${REPO_ROOT}/lib/TreeInput)
target_link_libraries(TreeInputTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(TreeInputTest)
