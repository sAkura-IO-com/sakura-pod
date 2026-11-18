# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sakura-pod)

# bt 组件编译选项（搬自上游）：IDF 6.1 Bluedroid 的 BCM_STRNCPY_S 把 248 字节
# 名字写进 248 字节缓冲，GCC 15 -Wstringop-truncation 报"可能截断"，IDF 默认
# -Werror 当成错误。非本项目代码、不影响运行（BT 名字按长度处理），只对 bt
# 组件关这一条警告。BT 关闭时 bt 是 INTERFACE 库，不能设 PRIVATE 属性，故判断。
if(CONFIG_BT_ENABLED)
    idf_component_get_property(_bt_lib bt COMPONENT_LIB)
    if(TARGET ${_bt_lib})
        target_compile_options(${_bt_lib} PRIVATE -Wno-stringop-truncation)
    endif()
endif()
