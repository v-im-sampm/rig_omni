# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Add this line to disable the specific warning
add_compile_options(-Wno-missing-field-initializers)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)

set(PROJECT_VER "3.7.0")  # 默认兜底值，由版本脚本或 idf.py board-select 时覆盖

# Parse the active sdkconfig to determine project name based on board type.
# Packaging builds pass an isolated SDKCONFIG path so they do not overwrite the
# developer's sdkconfig in the source tree.
if(DEFINED SDKCONFIG)
    get_filename_component(RIG_SDKCONFIG_FILE "${SDKCONFIG}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
else()
    set(RIG_SDKCONFIG_FILE "${CMAKE_SOURCE_DIR}/sdkconfig")
endif()

if(EXISTS "${RIG_SDKCONFIG_FILE}")
    file(STRINGS "${RIG_SDKCONFIG_FILE}" SDKCONFIG_LINES)
    foreach(LINE ${SDKCONFIG_LINES})
        if(LINE MATCHES "CONFIG_BOARD_TYPE_PUPPY=y")
            set(PROJECT_BIN_NAME "rig-puppy")
            set(BOARD_DIR "puppy")
        elseif(LINE MATCHES "CONFIG_BOARD_TYPE_HOVER=y")
            set(PROJECT_BIN_NAME "rig-hover")
            set(BOARD_DIR "hover")
        elseif(LINE MATCHES "CONFIG_BOARD_TYPE_ARM=y")
            set(PROJECT_BIN_NAME "rig-arm")
            set(BOARD_DIR "arm")
        elseif(LINE MATCHES "CONFIG_BOARD_TYPE_TARS=y")
            set(PROJECT_BIN_NAME "rig-tars")
            set(BOARD_DIR "tars")
        endif()
    endforeach()
endif()
if(NOT PROJECT_BIN_NAME)
    set(PROJECT_BIN_NAME "rig-omni")
endif()

# 从板级 version.txt 读取版本号，取代全局统一版本
if(DEFINED BOARD_DIR)
    set(BOARD_VERSION_FILE "${CMAKE_SOURCE_DIR}/main/boards/${BOARD_DIR}/version.txt")
    if(EXISTS "${BOARD_VERSION_FILE}")
        file(STRINGS "${BOARD_VERSION_FILE}" BOARD_VERSION LIMIT_COUNT 1)
        if(BOARD_VERSION)
            string(STRIP "${BOARD_VERSION}" BOARD_VERSION)
            set(PROJECT_VER "${BOARD_VERSION}")
            message(STATUS "Board [${BOARD_DIR}] version: ${PROJECT_VER}")
        endif()
    endif()
endif()
project(${PROJECT_BIN_NAME})

# Isolate ESP-DL's S3 TIE728 assembly kernels from ESP-SR's prebuilt libdl_lib.a.
# Both components export the same dl_tie728_* symbol names with incompatible ArgsType
# struct ABIs; without renaming, libdl_lib.a silently hijacks esp-dl's Conv2D calls.
if(IDF_TARGET STREQUAL "esp32s3" AND TARGET __idf_espressif__esp-dl)
    set(ESPDL_REDEF_FILE "${CMAKE_BINARY_DIR}/espdl_redef_syms.txt")
    file(WRITE "${ESPDL_REDEF_FILE}"
        "dl_tie728_bzero espdl_tie728_bzero\n"
        "dl_tie728_bzero_128b espdl_tie728_bzero_128b\n"
        "dl_tie728_memcpy espdl_tie728_memcpy\n"
        "dl_tie728_memset_8b espdl_tie728_memset_8b\n"
        "dl_tie728_memset_16b espdl_tie728_memset_16b\n"
        "dl_tie728_memset_32b espdl_tie728_memset_32b\n"
        "dl_tie728_s8_conv2d_11cn espdl_tie728_s8_conv2d_11cn\n"
        "dl_tie728_s8_conv2d_11cn_relu espdl_tie728_s8_conv2d_11cn_relu\n"
        "dl_tie728_s8_conv2d_11cn_prelu espdl_tie728_s8_conv2d_11cn_prelu\n"
        "dl_tie728_s8_unaligned_conv2d_11cn espdl_tie728_s8_unaligned_conv2d_11cn\n"
        "dl_tie728_s8_conv2d_33cn espdl_tie728_s8_conv2d_33cn\n"
        "dl_tie728_s8_conv2d_33cn_relu espdl_tie728_s8_conv2d_33cn_relu\n"
        "dl_tie728_s8_conv2d_33cn_prelu espdl_tie728_s8_conv2d_33cn_prelu\n"
        "dl_tie728_s8_unaligned_conv2d_33cn espdl_tie728_s8_unaligned_conv2d_33cn\n"
        "dl_tie728_s8_conv2d_hwcn espdl_tie728_s8_conv2d_hwcn\n"
        "dl_tie728_s8_conv2d_hwcn_relu espdl_tie728_s8_conv2d_hwcn_relu\n"
        "dl_tie728_s8_conv2d_hwcn_prelu espdl_tie728_s8_conv2d_hwcn_prelu\n"
        "dl_tie728_s8_unaligned_conv2d_hwcn espdl_tie728_s8_unaligned_conv2d_hwcn\n"
        "dl_tie728_s16_conv2d_11cn espdl_tie728_s16_conv2d_11cn\n"
        "dl_tie728_s16_conv2d_11cn_relu espdl_tie728_s16_conv2d_11cn_relu\n"
        "dl_tie728_s16_conv2d_11cn_prelu espdl_tie728_s16_conv2d_11cn_prelu\n"
        "dl_tie728_s16_conv2d_11cn_bias espdl_tie728_s16_conv2d_11cn_bias\n"
        "dl_tie728_s16_conv2d_11cn_bias_relu espdl_tie728_s16_conv2d_11cn_bias_relu\n"
        "dl_tie728_s16_conv2d_11cn_bias_prelu espdl_tie728_s16_conv2d_11cn_bias_prelu\n"
        "dl_tie728_s16_conv2d_33cn espdl_tie728_s16_conv2d_33cn\n"
        "dl_tie728_s16_conv2d_33cn_relu espdl_tie728_s16_conv2d_33cn_relu\n"
        "dl_tie728_s16_conv2d_33cn_prelu espdl_tie728_s16_conv2d_33cn_prelu\n"
        "dl_tie728_s16_conv2d_33cn_bias espdl_tie728_s16_conv2d_33cn_bias\n"
        "dl_tie728_s16_conv2d_33cn_bias_relu espdl_tie728_s16_conv2d_33cn_bias_relu\n"
        "dl_tie728_s16_conv2d_33cn_bias_prelu espdl_tie728_s16_conv2d_33cn_bias_prelu\n"
        "dl_tie728_s16_conv2d_hwcn espdl_tie728_s16_conv2d_hwcn\n"
        "dl_tie728_s16_conv2d_hwcn_relu espdl_tie728_s16_conv2d_hwcn_relu\n"
        "dl_tie728_s16_conv2d_hwcn_prelu espdl_tie728_s16_conv2d_hwcn_prelu\n"
        "dl_tie728_s16_conv2d_hwcn_bias espdl_tie728_s16_conv2d_hwcn_bias\n"
        "dl_tie728_s16_conv2d_hwcn_bias_relu espdl_tie728_s16_conv2d_hwcn_bias_relu\n"
        "dl_tie728_s16_conv2d_hwcn_bias_prelu espdl_tie728_s16_conv2d_hwcn_bias_prelu\n"
    )
    add_custom_command(TARGET ${PROJECT_BIN_NAME}.elf PRE_LINK
        COMMAND ${CMAKE_OBJCOPY} --redefine-syms=${ESPDL_REDEF_FILE} $<TARGET_FILE:__idf_espressif__esp-dl>
        COMMENT "Namespacing esp-dl TIE728 symbols to avoid esp-sr libdl_lib.a ABI collision"
    )
endif()

# 自定义命令：显示当前编译的板子和版本信息
# 用法: idf.py board-info
add_custom_target(board-info
    COMMAND ${CMAKE_COMMAND} -E echo "========================================"
    COMMAND ${CMAKE_COMMAND} -E echo "  Board:      ${PROJECT_BIN_NAME}"
    COMMAND ${CMAKE_COMMAND} -E echo "  Version:    ${PROJECT_VER}"
    COMMAND ${CMAKE_COMMAND} -E echo "  Chip:       ${IDF_TARGET}"
    COMMAND ${CMAKE_COMMAND} -E echo "  ESP-IDF:    $ENV{IDF_PATH}"
    COMMAND ${CMAKE_COMMAND} -E echo "  Ver File:   main/boards/${BOARD_DIR}/version.txt"
    COMMAND ${CMAKE_COMMAND} -E echo "========================================"
)
