cmake_minimum_required(VERSION 3.8)
project(canhub_ros2)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(can_msgs REQUIRED)

# canhub/src 里的 ringbuf.c 直接复用，不复制第二份
set(CANHUB_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../src)
add_library(canhub_ringbuf STATIC ${CANHUB_CORE_DIR}/ringbuf.c)
target_include_directories(canhub_ringbuf PUBLIC ${CANHUB_CORE_DIR})

add_executable(canhub_node src/canhub_node.cpp)
ament_target_dependencies(canhub_node rclcpp can_msgs)
target_link_libraries(canhub_node canhub_ringbuf)

install(TARGETS canhub_node
  DESTINATION lib/${PROJECT_NAME}
)

install(DIRECTORY launch
  DESTINATION share/${PROJECT_NAME}
)

ament_package()
