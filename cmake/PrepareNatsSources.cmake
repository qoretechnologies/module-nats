# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# Compiles the patched private copies of the pinned nats.c sources (see NatsSourcePatches.cmake) in place of the
# originals; the downloaded checkout stays intact.
include("${CMAKE_CURRENT_LIST_DIR}/NatsSourcePatches.cmake")

# <version> is the release of the sources (the one that the bundled build fetches)
function(qore_prepare_nats_sources source_dir version)
    if(NOT DEFINED QORE_NATS_PATCHED_FILES_${version})
        message(FATAL_ERROR "nats.c v${version} is not supported; see cmake/NatsSourcePatches.cmake")
    endif()
    get_target_property(sources nats_static SOURCES)
    foreach(file IN LISTS QORE_NATS_PATCHED_FILES_${version})
        set(original "${source_dir}/src/${file}")
        list(FIND sources "${original}" index)
        if(index EQUAL -1)
            message(FATAL_ERROR "nats_static does not compile expected source: ${original}")
        endif()
        qore_patch_nats_source("${source_dir}" "${file}" "${version}" content)
        set(output "${CMAKE_CURRENT_BINARY_DIR}/nats-sources/${file}")
        file(GENERATE OUTPUT "${output}" CONTENT "${content}")
        set_source_files_properties("${output}" TARGET_DIRECTORY nats_static PROPERTIES GENERATED TRUE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
        list(REMOVE_AT sources ${index})
        list(APPEND sources "${output}")
    endforeach()
    set_property(TARGET nats_static PROPERTY SOURCES "${sources}")
endfunction()
