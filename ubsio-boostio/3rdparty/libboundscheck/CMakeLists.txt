# --- 路径设置 ---
set(SOURCE_DIR ${PROJECT_3RDPARTY_SRC_DIR}/libboundscheck/libboundscheck)
set(LIBBOUNDCHECK_INSTALL_DIR "${PROJECT_3RDPARTY_BIN_DIR}/libboundscheck")
set(LIBBOUNDCHECK_STAGED_LIBRARY "${LIBBOUNDCHECK_INSTALL_DIR}/lib/libboundscheck.so")

message(STATUS "LIBBOUNDCHECK_INSTALL_DIR: ${LIBBOUNDCHECK_INSTALL_DIR}")

find_path(LIBBOUNDCHECK_FINAL_INCLUDE
        NAMES securec.h
        PATHS /usr/include ${LIBBOUNDCHECK_INSTALL_DIR}/include
        NO_DEFAULT_PATH
)

find_library(LIBBOUNDCHECK_FINAL_LIBRARY
        NAMES libboundscheck.so boundscheck
        PATHS /usr/lib64 /usr/lib ${LIBBOUNDCHECK_INSTALL_DIR}/lib
        NO_DEFAULT_PATH
)

if(NOT LIBBOUNDCHECK_FINAL_INCLUDE OR NOT LIBBOUNDCHECK_FINAL_LIBRARY)
    message(STATUS "libboundscheck not found! Attempting to build from source...")

    if(NOT EXISTS "${SOURCE_DIR}/Makefile")
        include(FetchContent)
        FetchContent_Declare(
                libboundscheck_src
                GIT_REPOSITORY https://gitcode.com/openeuler/libboundscheck.git
                GIT_TAG        v1.1.16
                SOURCE_DIR     ${SOURCE_DIR}
        )
        FetchContent_MakeAvailable(libboundscheck_src)
    endif()

    execute_process(
            COMMAND make CC=gcc -j8
            WORKING_DIRECTORY ${SOURCE_DIR}
            RESULT_VARIABLE MAKE_RESULT
    )

    if(NOT MAKE_RESULT EQUAL 0)
        message(FATAL_ERROR "Failed to build libboundscheck from source!")
    endif()

    file(MAKE_DIRECTORY ${LIBBOUNDCHECK_INSTALL_DIR}/lib)
    file(MAKE_DIRECTORY ${LIBBOUNDCHECK_INSTALL_DIR}/include)

    file(COPY ${SOURCE_DIR}/lib/ DESTINATION ${LIBBOUNDCHECK_INSTALL_DIR}/lib)
    file(COPY ${SOURCE_DIR}/include/ DESTINATION ${LIBBOUNDCHECK_INSTALL_DIR}/include)

    set(LIBBOUNDCHECK_FINAL_INCLUDE "${LIBBOUNDCHECK_INSTALL_DIR}/include")
    set(LIBBOUNDCHECK_FINAL_LIBRARY "${LIBBOUNDCHECK_STAGED_LIBRARY}")
else()
    # 系统已安装 libboundscheck 时不再编译，但仍要把运行库放到打包目录，
    # 否则 dist/lib 库包和 tar 软件包会缺少该三方依赖。
    get_filename_component(LIBBOUNDCHECK_SYSTEM_LIBRARY_REAL
            "${LIBBOUNDCHECK_FINAL_LIBRARY}" REALPATH)
    get_filename_component(LIBBOUNDCHECK_STAGED_LIBRARY_REAL
            "${LIBBOUNDCHECK_STAGED_LIBRARY}" REALPATH)
    if(NOT "${LIBBOUNDCHECK_SYSTEM_LIBRARY_REAL}" STREQUAL "${LIBBOUNDCHECK_STAGED_LIBRARY_REAL}")
        message(STATUS "Staging system libboundscheck: ${LIBBOUNDCHECK_SYSTEM_LIBRARY_REAL}")
        file(MAKE_DIRECTORY "${LIBBOUNDCHECK_INSTALL_DIR}/lib")
        execute_process(
                COMMAND ${CMAKE_COMMAND} -E copy "${LIBBOUNDCHECK_SYSTEM_LIBRARY_REAL}"
                        "${LIBBOUNDCHECK_STAGED_LIBRARY}"
                RESULT_VARIABLE LIBBOUNDCHECK_STAGE_RESULT
        )
        if(NOT LIBBOUNDCHECK_STAGE_RESULT EQUAL 0)
            message(FATAL_ERROR "Failed to copy system libboundscheck to ${LIBBOUNDCHECK_STAGED_LIBRARY}!")
        endif()
    endif()
    set(LIBBOUNDCHECK_FINAL_LIBRARY "${LIBBOUNDCHECK_STAGED_LIBRARY}")
endif()

if(NOT TARGET boundscheck_lib)
    get_filename_component(BC_LIB_DIR "${LIBBOUNDCHECK_FINAL_LIBRARY}" DIRECTORY)

    add_library(boundscheck_lib INTERFACE IMPORTED GLOBAL)

    set_target_properties(boundscheck_lib PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${LIBBOUNDCHECK_FINAL_INCLUDE}"
            INTERFACE_LINK_LIBRARIES "-L${BC_LIB_DIR} -lboundscheck"
    )

    set(LIBBOUNDCHECK_LIBRARIES boundscheck_lib CACHE INTERNAL "libboundscheck libraries")
    set(LIBBOUNDCHECK_INCLUDE_DIRS "${LIBBOUNDCHECK_FINAL_INCLUDE}" CACHE INTERNAL "libboundscheck includes")
endif()

message(STATUS "libboundscheck Target defined: ${LIBBOUNDCHECK_FINAL_LIBRARY}")
