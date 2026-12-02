# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# Applies the module's fixes (NatsSourcePatches.cmake) in place to a nats.c checkout of a supported release (3.12.0,
# 3.13.0) that is built and installed separately, as the CI jobs and a package build do:
#   cmake -DNATS_SOURCE_DIR=<checkout> -P cmake/PatchNatsSources.cmake
# The state of the checkout is told by the hashes of its files: a pristine release is patched, a checkout that has
# the fixes is left as it is, and anything else is refused.  All files are patched in memory before any is written.
if(NOT NATS_SOURCE_DIR)
    message(FATAL_ERROR "usage: cmake -DNATS_SOURCE_DIR=<nats.c checkout> -P PatchNatsSources.cmake")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/NatsSourcePatches.cmake")
qore_nats_checkout_state("${NATS_SOURCE_DIR}" version state)
if(state STREQUAL "patched")
    message(STATUS "the nats.c v${version} sources in ${NATS_SOURCE_DIR} already have the module's fixes")
    return()
elseif(NOT state STREQUAL "pristine")
    string(JOIN ", " versions ${QORE_NATS_VERSIONS})
    message(FATAL_ERROR "the nats.c sources in ${NATS_SOURCE_DIR} are neither those of a supported release "
        "(${versions}) nor those releases with the module's fixes: the files that the fixes change "
        "(QORE_NATS_PATCHED_FILES_<version> in cmake/NatsSourcePatches.cmake) were modified otherwise, also by an "
        "older version of the fixes (fetch the release again then), or the release is not supported")
endif()
set(index 0)
foreach(file IN LISTS QORE_NATS_PATCHED_FILES_${version})
    qore_patch_nats_source("${NATS_SOURCE_DIR}" "${file}" "${version}" "patched_${index}")
    math(EXPR index "${index} + 1")
endforeach()
set(index 0)
foreach(file IN LISTS QORE_NATS_PATCHED_FILES_${version})
    file(WRITE "${NATS_SOURCE_DIR}/src/${file}" "${patched_${index}}")
    math(EXPR index "${index} + 1")
endforeach()
message(STATUS "applied the module's fixes to the nats.c v${version} sources in ${NATS_SOURCE_DIR}")
