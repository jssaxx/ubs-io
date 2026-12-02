add_library(xds_runtime STATIC
    "${XDS_RUNTIME_DIR}/nds_api.c"
    "${XDS_RUNTIME_DIR}/p2p_common.c"
)
set_target_properties(xds_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(xds_runtime PUBLIC "${XDS_RUNTIME_DIR}" PRIVATE "${XDS_UAPI_DIR}")
target_compile_options(xds_runtime PRIVATE
    -Wall -Wextra -Werror -fstack-protector-strong -fno-omit-frame-pointer -ftrapv
)

add_library(ascend_nds SHARED
    ascend_nds_capi.cpp
)

target_include_directories(ascend_nds PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(ascend_nds PRIVATE xds_runtime pthread)
target_compile_options(ascend_nds PRIVATE -fstack-protector-strong -fno-omit-frame-pointer -ftrapv)
target_link_options(ascend_nds PRIVATE
    -Wl,-z,noexecstack -Wl,-z,relro -Wl,-z,now -Wl,--no-undefined
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/ascend_nds.map"
)

set_target_properties(ascend_nds PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    OUTPUT_NAME ascend_nds
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ascend_nds.map"
)

if (UBSIO_ENABLE_ORIGIN_RUNPATH)
    set_target_properties(ascend_nds PROPERTIES
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN"
    )
endif()

install(TARGETS ascend_nds
    LIBRARY DESTINATION ${OUTPUT_PATH}/lib
    ARCHIVE DESTINATION ${OUTPUT_PATH}/lib
    RUNTIME DESTINATION ${OUTPUT_PATH}/lib
)

install(CODE "
    file(GLOB nds_runtime_files
        \"\$ENV{DESTDIR}${OUTPUT_PATH}/lib/libnds.so\"
        \"\$ENV{DESTDIR}${OUTPUT_PATH}/lib/libnds.so.*\")
    if(nds_runtime_files)
        file(REMOVE \${nds_runtime_files})
    endif()
")

install(FILES ${PROJECT_SOURCE_DIR}/include/ascend_nds.h
    DESTINATION ${OUTPUT_PATH}/include
)
