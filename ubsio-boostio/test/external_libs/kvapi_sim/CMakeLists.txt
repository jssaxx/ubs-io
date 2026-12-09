# libkvapi_sim：自研 SNIA 兼容仿真库（虚拟对象存储）
# 独立 CMake 目标产出单个 libkvapi_sim.so；不进 src/ 产品面，主干构建零依赖。
# 产品与 UT 构建均产出：Build/ 目录（bio_test 同目录，run_dt.sh 的 LD_LIBRARY_PATH
# 同源）与 make install 后的产品部署库目录（${TARGET_INSTALL_LIB_DIR}），
# 供 bio.underfs.kvu.lib_path 或 LD_LIBRARY_PATH/默认名加载。
add_library(kvapi_sim SHARED kv_sim.cpp)

set_target_properties(kvapi_sim PROPERTIES
    OUTPUT_NAME "kvapi_sim"
    CXX_STANDARD 14
    POSITION_INDEPENDENT_CODE ON)

# 与 bio_test 同目录输出（run_dt.sh 的 LD_LIBRARY_PATH / lib_path 配置同源）
set_target_properties(kvapi_sim PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# 产品构建安装：与 bio_server 等部署库同目录，server 启动 dlopen 默认名命中
install(TARGETS kvapi_sim DESTINATION ${TARGET_INSTALL_LIB_DIR}/
        PERMISSIONS OWNER_WRITE OWNER_READ OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
                    WORLD_READ WORLD_EXECUTE)
