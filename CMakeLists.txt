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

# 每次编译完成后自动收集编译产物到 Demo/debug/，并自动生成与单片机一致的 _crc.bin 和标准 JSON info.txt
# 依赖 gen_project_binary（内部依赖 gen_Demo_binary -> .bin_timestamp），保证在 Demo.bin 生成完毕之后执行；
# ALL 目标确保无论通过 idf.py build、IDE 编译按钮还是直接 ninja 构建都会自动运行，无需手动打包。
if(NOT PYTHON)
    set(PYTHON python)
endif()
# OTA 打包脚本路径：优先使用工作区父目录 Tools/ota_pack.py（保持本机既有布局），
# 独立克隆 GitHub 仓库时回退到仓库内 Tools/ota_pack.py（随仓库提交，开箱即可编译）
set(OTA_PACK_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/../Tools/ota_pack.py")
if(NOT EXISTS "${OTA_PACK_SCRIPT}")
    set(OTA_PACK_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/Tools/ota_pack.py")
endif()
add_custom_target(auto_ota_pkg ALL
    COMMAND ${PYTHON} "${OTA_PACK_SCRIPT}"
            --bin "${CMAKE_CURRENT_BINARY_DIR}/Demo.bin"
            --collect-dir "${CMAKE_CURRENT_LIST_DIR}/debug"
            --clean
    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
    COMMENT "Auto collecting firmware to debug/ and generating OTA _crc.bin + info.txt"
    VERBATIM
)
add_dependencies(auto_ota_pkg gen_project_binary)

# (END OF FILE)
