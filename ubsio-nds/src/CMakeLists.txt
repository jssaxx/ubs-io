# Let GNU Make expand the upstream source list without building libnds.so.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${XDS_RUNTIME_DIR}/Makefile")
execute_process(
    COMMAND make -s --no-print-directory -f Makefile
        "--eval=ubsio-nds-sources: ; @$(info $(NDS_SRCS))" ubsio-nds-sources
    WORKING_DIRECTORY "${XDS_RUNTIME_DIR}"
    RESULT_VARIABLE xds_make_result
    OUTPUT_VARIABLE xds_sources
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if (NOT xds_make_result STREQUAL "0" OR xds_sources STREQUAL "")
    message(FATAL_ERROR "Failed to read NDS_SRCS from ${XDS_RUNTIME_DIR}/Makefile")
endif()
separate_arguments(xds_sources UNIX_COMMAND "${xds_sources}")
list(TRANSFORM xds_sources PREPEND "${XDS_RUNTIME_DIR}/")

add_library(xds_runtime STATIC ${xds_sources})
target_link_libraries(xds_runtime PRIVATE ${CMAKE_DL_LIBS})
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
