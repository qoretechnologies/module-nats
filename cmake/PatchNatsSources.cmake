# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# Applies the module's fixes (NatsSourcePatches.cmake) in place to a pinned nats.c v3.12.0 checkout that is built
# and installed separately, as the CI jobs do:
#   cmake -DNATS_SOURCE_DIR=<checkout> -P cmake/PatchNatsSources.cmake
# All files are patched in memory before any is written, so a checkout that a fix cannot be applied to is left
# unchanged; a checkout that was patched before is left as it is.
if(NOT NATS_SOURCE_DIR)
    message(FATAL_ERROR "usage: cmake -DNATS_SOURCE_DIR=<nats.c checkout> -P PatchNatsSources.cmake")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/NatsSourcePatches.cmake")
set(marker "${NATS_SOURCE_DIR}/src/.qore-nats-patched")
if(EXISTS "${marker}")
    message(STATUS "the nats.c sources in ${NATS_SOURCE_DIR} are already patched")
    return()
endif()
set(index 0)
foreach(file hash IN ZIP_LISTS QORE_NATS_PATCHED_FILES QORE_NATS_PATCHED_HASHES)
    qore_patch_nats_source("${NATS_SOURCE_DIR}" "${file}" "${hash}" "patched_${index}")
    math(EXPR index "${index} + 1")
endforeach()
set(index 0)
foreach(file IN LISTS QORE_NATS_PATCHED_FILES)
    file(WRITE "${NATS_SOURCE_DIR}/src/${file}" "${patched_${index}}")
    math(EXPR index "${index} + 1")
endforeach()
file(WRITE "${marker}" "patched by the qore nats module (cmake/NatsSourcePatches.cmake)\n")
message(STATUS "patched the nats.c sources in ${NATS_SOURCE_DIR}")
