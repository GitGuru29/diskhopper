add_executable(core_tests
  core_tests.cpp
)

target_link_libraries(core_tests PRIVATE
  diskhopper_classifier
  diskhopper_cleaner
  diskhopper_scanner
  diskhopper_rules
  diskhopper_platform
)

add_test(NAME core_tests COMMAND core_tests)

add_executable(bridge_tests
  bridge_tests.cpp
)

target_link_libraries(bridge_tests PRIVATE
  diskhopper_bridge
)

add_test(NAME bridge_tests COMMAND bridge_tests)
