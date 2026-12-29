# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/hardware/bsp"
    "${CMAKE_CURRENT_LIST_DIR}/hardware/drivers"
    "${CMAKE_CURRENT_LIST_DIR}/shell"
    "${CMAKE_CURRENT_LIST_DIR}/tasks"
    "${CMAKE_CURRENT_LIST_DIR}/lwip_app"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(Demo)

# (END OF FILE)
