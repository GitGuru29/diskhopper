add_library(diskhopper_bridge STATIC
  src/Bridge.cpp
  src/ScheduleBridge.cpp
)

target_include_directories(diskhopper_bridge PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(diskhopper_bridge PUBLIC
  diskhopper_scanner
  diskhopper_classifier
  diskhopper_cleaner
  diskhopper_platform
  diskhopper_rules
)
