# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# ubs-io is licensed under the Mulan PSL v2.
include(FetchContent)
if(NOT "$ENV{FETCHCONTENT_SOURCE_DIR_XDS}" STREQUAL "")
    set(FETCHCONTENT_SOURCE_DIR_XDS "$ENV{FETCHCONTENT_SOURCE_DIR_XDS}" CACHE PATH "Local XDS source tree")
endif()
if(NOT FETCHCONTENT_SOURCE_DIR_XDS)
    find_package(Git REQUIRED)
endif()

set(xds_repository https://gitcode.com/openeuler/kernel.git)
set(xds_commit 47fcb3e85f045db51d836625e1f88e79eca08a78)
FetchContent_Declare(xds
    SOURCE_DIR "${FETCHCONTENT_BASE_DIR}/xds-openeuler-src"
    DOWNLOAD_COMMAND "${GIT_EXECUTABLE}" init --quiet <SOURCE_DIR>
        COMMAND "${GIT_EXECUTABLE}" -C <SOURCE_DIR> config remote.origin.url "${xds_repository}"
        COMMAND "${GIT_EXECUTABLE}" -C <SOURCE_DIR> fetch --depth=1 --no-tags --filter=blob:none
            origin "${xds_commit}"
        COMMAND "${GIT_EXECUTABLE}" -C <SOURCE_DIR> sparse-checkout set --no-cone
            /tools/lib/nds/file_p2p/ /tools/include/uapi/linux/nds_p2p.h
        COMMAND "${GIT_EXECUTABLE}" -C <SOURCE_DIR> checkout --detach "${xds_commit}"
    UPDATE_COMMAND ""
)
FetchContent_MakeAvailable(xds)

set(XDS_RUNTIME_DIR "${xds_SOURCE_DIR}/tools/lib/nds/file_p2p")
set(XDS_UAPI_DIR "${xds_SOURCE_DIR}/tools/include/uapi")
