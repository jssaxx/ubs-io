# release 默认不编bio_console, 加上--cli, 编
if ("${OPEN_RELEASE}" STREQUAL "OFF" OR ("${OPEN_RELEASE}" STREQUAL "ON" AND "${OPEN_CLI}" STREQUAL "ON"))
    add_subdirectory(benchmarks)
endif()

if ("${OPEN_TP}" STREQUAL "ON" OR "${OPEN_CLI}" STREQUAL "ON" OR ${CMAKE_BUILD_TYPE} STREQUAL "debug")
    add_subdirectory(tools)
endif()

# libkvapi_sim 仿真库（kvu 后端交付载体，server 进程 dlopen 运行期加载）：
# 仅 OPEN_KVU_SIM=ON 的产品构建或 UT 构建产出；ceph/hdfs 交付包不携带
if ("${OPEN_KVU_SIM}" STREQUAL "ON" OR ${DEBUG_UT} MATCHES "ON")
    add_subdirectory(external_libs/kvapi_sim)
endif()

if (${DEBUG_UT} MATCHES "ON")
    add_subdirectory(llt)
    include(${PROJECT_SOURCE_DIR}/test/tools/scripts/mockcpp.cmake)
endif()