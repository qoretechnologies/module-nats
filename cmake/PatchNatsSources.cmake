# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# Applies the module's fixes (NatsSourcePatches.cmake) in place to a pinned nats.c v3.12.0 checkout that is built
# and installed separately, as the CI jobs do:
#   cmake -DNATS_SOURCE_DIR=<checkout> -P cmake/PatchNatsSources.cmake
if(NOT NATS_SOURCE_DIR)
    message(FATAL_ERROR "usage: cmake -DNATS_SOURCE_DIR=<nats.c checkout> -P PatchNatsSources.cmake")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/NatsSourcePatches.cmake")
foreach(file hash IN ZIP_LISTS QORE_NATS_PATCHED_FILES QORE_NATS_PATCHED_HASHES)
    qore_patch_nats_source("${NATS_SOURCE_DIR}" "${file}" "${hash}" content)
    file(WRITE "${NATS_SOURCE_DIR}/src/${file}" "${content}")
endforeach()
message(STATUS "patched nats.c sources in ${NATS_SOURCE_DIR}")
