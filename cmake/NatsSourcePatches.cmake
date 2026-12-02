# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# The fixes that the module applies to the nats.c sources of the releases that it supports (3.12.0, which the
# bundled build uses, and 3.13.0); used by PrepareNatsSources.cmake for the bundled copy (private copies of the
# files) and by PatchNatsSources.cmake for a checkout that is built and installed (the CI jobs, a package build).
# Each file is checked against its hash in the release, so that a new release is reviewed, and the patched content
# against its expected hash, which also lets PatchNatsSources.cmake tell a patched checkout from a pristine one.
#
# - msg.c, url.c, util.c, glib/glib_last_error.c, conn.c (3.13.0 only): const is preserved through read-only searches
#   with glibc's type-generic string functions; URL/header tokenization operates on owned, mutable buffers.
# - micro_endpoint.c: micro_start_endpoint() holds the connection lock from the subscription of an endpoint until its
#   completion handler is set, so that a close of the connection (also one by the client itself, when the server is
#   gone) cannot close the subscription in between: cnats ignored the failure to set the handler, and the endpoint,
#   and so its service, never completed (qore#7877).  It also calls a test hook there (null unless a test sets it).
# - glib/glib_gc.c: the backport of upstream nats.c e35b7eb2 (nats-io/nats.c#1060, for #1059 and #1063):
#   natsGC_collect() refuses objects once the library is shutting down, so that the caller frees them:
#   nats_closeLib() joins the garbage collector thread before it waits for the threads that still hold references to
#   the library, and a subscription that such a thread released then was lost (qore#7877).  It also calls a test hook
#   when the collector thread ends (null unless a test sets it).
#
# Among these files, 3.13.0 differs from 3.12.0 in util.c, where the fixed code is the same in both, and in conn.c,
# whose const issue is new in 3.13.0: each release has its own list of patched files.

set(QORE_NATS_VERSIONS 3.12.0 3.13.0)
set(QORE_NATS_PATCHED_FILES_3.12.0 msg.c url.c util.c glib/glib_last_error.c micro_endpoint.c glib/glib_gc.c)
set(QORE_NATS_PATCHED_FILES_3.13.0 msg.c url.c util.c glib/glib_last_error.c micro_endpoint.c glib/glib_gc.c conn.c)
# the hashes of the files in each release, in the order of QORE_NATS_PATCHED_FILES_<version>
set(QORE_NATS_SOURCE_HASHES_3.12.0
    4b9048fefb1358976d1ab4ac556713999cd4818bb2728da9215bb93bfee6e2a2
    f76aeb81995684cf6332070d09bad1562f8d4f6dd26d27f8a50603555cbcd6eb
    65bcdc9e4d19ca1fb7ee6b83dc3a9fb3aac84868a4441164eef21f74e1c96086
    8b5829462bb217f4e24dc50fcc55d70aa57ed9843865ad63ffceaa3087306ea0
    d516f7d2802a515dfa26ec4585af7956d9326e112370d7750bae778693c1f5c1
    de5b79cbb1beb77b6771a0ba55d668143359247f0141e22b02d6ca09d85fb411)
set(QORE_NATS_SOURCE_HASHES_3.13.0
    4b9048fefb1358976d1ab4ac556713999cd4818bb2728da9215bb93bfee6e2a2
    f76aeb81995684cf6332070d09bad1562f8d4f6dd26d27f8a50603555cbcd6eb
    c1d948cf289595916ff943fcee309b1d89e38155f6bdc157f30ad77ed0dd0f8f
    8b5829462bb217f4e24dc50fcc55d70aa57ed9843865ad63ffceaa3087306ea0
    d516f7d2802a515dfa26ec4585af7956d9326e112370d7750bae778693c1f5c1
    de5b79cbb1beb77b6771a0ba55d668143359247f0141e22b02d6ca09d85fb411
    feeb03d723aaea6781417cee7c445aa46fe1fe4734ef3751616b0be22c7893ac)
# the hashes of the patched files
set(QORE_NATS_PATCHED_HASHES_3.12.0
    748cb0fa3b62cb7ff70006bf3600c49e421913ddb492050fe4abcb7efe9b89eb
    32604da92c24f629c47e392f982269c629dd5d1ba779a15be1ff4b2882e1d64c
    f597691c57ada0a64b5b1c65f2c570c2bf221d3ea1805adef580a3c0b4066175
    05aba06eed32f44b5d8f69e7956e06273c86e7448c445c6d05c279ce3216891c
    8a1f3fe9438dac7eaf70fc3a6061849f7004d55961a5aec16043224f6b2ee8f1
    beb8d4c507b170b012f794957527580c0b0bb54175cd81060d3fc213b4ffcbf9)
set(QORE_NATS_PATCHED_HASHES_3.13.0
    748cb0fa3b62cb7ff70006bf3600c49e421913ddb492050fe4abcb7efe9b89eb
    32604da92c24f629c47e392f982269c629dd5d1ba779a15be1ff4b2882e1d64c
    e2e7c54b3280642f031c046fee79f78966069369724107ceef7bca074d26c0dc
    05aba06eed32f44b5d8f69e7956e06273c86e7448c445c6d05c279ce3216891c
    8a1f3fe9438dac7eaf70fc3a6061849f7004d55961a5aec16043224f6b2ee8f1
    beb8d4c507b170b012f794957527580c0b0bb54175cd81060d3fc213b4ffcbf9
    815f9536216d259d30e7ada785879df5f93a4c4ac0d8c4f9d6205e9513b8d8e1)

# replaces text that must be there
macro(_qore_nats_replace from to)
    string(FIND "${content}" "${from}" _qore_nats_pos)
    if(_qore_nats_pos EQUAL -1)
        message(FATAL_ERROR "nats.c source ${file}: the text to patch was not found: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" content "${content}")
endmacro()

# returns the hash of <file> in a list of hashes in the order of QORE_NATS_PATCHED_FILES_<version>
function(_qore_nats_file_hash version list_var file out_var)
    list(FIND QORE_NATS_PATCHED_FILES_${version} "${file}" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "nats.c v${version} source ${file} is not patched by the module")
    endif()
    list(GET ${list_var} ${index} hash)
    set(${out_var} "${hash}" PARENT_SCOPE)
endfunction()

# sets <out_version> to the supported release whose files the checkout has, and <out_state> to "pristine" (as
# released) or "patched" (with the module's fixes); both are empty if the files are neither
function(qore_nats_checkout_state source_dir out_version out_state)
    set(${out_version} "" PARENT_SCOPE)
    set(${out_state} "" PARENT_SCOPE)
    foreach(version IN LISTS QORE_NATS_VERSIONS)
        foreach(state pristine patched)
            if(state STREQUAL "pristine")
                set(list_var QORE_NATS_SOURCE_HASHES_${version})
            else()
                set(list_var QORE_NATS_PATCHED_HASHES_${version})
            endif()
            set(match TRUE)
            foreach(file hash IN ZIP_LISTS QORE_NATS_PATCHED_FILES_${version} ${list_var})
                set(path "${source_dir}/src/${file}")
                if(NOT EXISTS "${path}")
                    set(match FALSE)
                    break()
                endif()
                file(SHA256 "${path}" actual_hash)
                if(NOT actual_hash STREQUAL hash)
                    set(match FALSE)
                    break()
                endif()
            endforeach()
            if(match)
                set(${out_version} "${version}" PARENT_SCOPE)
                set(${out_state} "${state}" PARENT_SCOPE)
                return()
            endif()
        endforeach()
    endforeach()
endfunction()

# reads the source file <source_dir>/src/<file> of the nats.c release <version>, checks its hash and sets
# <out_var> to the patched content, whose hash is checked too
function(qore_patch_nats_source source_dir file version out_var)
    if(NOT DEFINED QORE_NATS_SOURCE_HASHES_${version})
        message(FATAL_ERROR "nats.c v${version} is not supported; see cmake/NatsSourcePatches.cmake")
    endif()
    _qore_nats_file_hash(${version} QORE_NATS_SOURCE_HASHES_${version} "${file}" hash)
    _qore_nats_file_hash(${version} QORE_NATS_PATCHED_HASHES_${version} "${file}" patched_hash)
    set(original "${source_dir}/src/${file}")
    file(SHA256 "${original}" actual_hash)
    if(NOT actual_hash STREQUAL hash)
        message(FATAL_ERROR "nats.c v${version} source changed: ${file}; review the fixes in "
            "cmake/NatsSourcePatches.cmake")
    endif()
    file(READ "${original}" content)
    if(file STREQUAL "msg.c")
        _qore_nats_replace("strchr((const char*) ptr, (int) ':')" "strchr(ptr, (int) ':')")
    elseif(file STREQUAL "url.c")
        # Both pointers address the mutable allocation returned by nats_Trim.
        _qore_nats_replace("strrchr(host, ']')" "strrchr((char*) host, ']')")
        _qore_nats_replace("strchr(port, '/')" "strchr((char*) port, '/')")
    elseif(file STREQUAL "conn.c")
        # the end of the JetStream context ID of a response subject, which is only measured from the marker
        _qore_nats_replace("char *end = strchr(marker, '_');" "const char *end = strchr(marker, '_');")
    elseif(file STREQUAL "util.c")
        _qore_nats_replace("char        *tok        = NULL;" "const char  *tok        = NULL;")
        _qore_nats_replace("char *tmp;" "const char *tmp;")
    elseif(file STREQUAL "glib/glib_last_error.c")
        _qore_nats_replace("static char*\n_getErrorShortFileName" "static const char*\n_getErrorShortFileName")
        _qore_nats_replace("char *file = strstr(fileName, \"src\");" "const char *file = strstr(fileName, \"src\");")
        _qore_nats_replace("file = (char*) fileName;" "file = fileName;")
    elseif(file STREQUAL "micro_endpoint.c")
        _qore_nats_replace([=[#include "microp.h"
#include "util.h"
]=] [=[#include "microp.h"
#include "conn.h"
#include "util.h"

// qore: a test hook called when an endpoint is subscribed, before its completion handler is set; null unless a test
// sets it
void (*qore_nats_micro_endpoint_subscribed_hook)(natsConnection *nc, const char *subject) = NULL;
]=])
        _qore_nats_replace([=[    const char *queueGroup = micro_queue_group_for_endpoint(ep);
    if (ep->is_monitoring_endpoint || (queueGroup == NULL))
        s = natsConnection_Subscribe(&sub, ep->m->nc, ep->subject, _handle_request, ep);
    else
        s = natsConnection_QueueSubscribe(&sub, ep->m->nc, ep->subject, queueGroup, _handle_request, ep);

    if (s == NATS_OK)
    {
        // extra retain for the subscription since we'll need to hold it until
        // on_complete.
        micro_lock_endpoint(ep);
        ep->refs++;
        ep->sub = sub;
        micro_unlock_endpoint(ep);

        natsSubscription_SetOnCompleteCB(sub, micro_release_endpoint_when_unsubscribed, ep);
    }
    else
    {
        natsSubscription_Destroy(sub); // likely always a no-op.
    }
]=] [=[    const char *queueGroup = micro_queue_group_for_endpoint(ep);
    // qore: the connection lock (a recursive one) is held from the subscription until its completion handler is set,
    // so that a close of the connection, which takes the lock to close the subscriptions, cannot close it in between:
    // the handler could then not be set, and the endpoint would never be complete
    natsConn_Lock(ep->m->nc);
    if (ep->is_monitoring_endpoint || (queueGroup == NULL))
        s = natsConnection_Subscribe(&sub, ep->m->nc, ep->subject, _handle_request, ep);
    else
        s = natsConnection_QueueSubscribe(&sub, ep->m->nc, ep->subject, queueGroup, _handle_request, ep);

    if (s == NATS_OK)
    {
        if (qore_nats_micro_endpoint_subscribed_hook != NULL)
            (*qore_nats_micro_endpoint_subscribed_hook)(ep->m->nc, ep->subject);

        // extra retain for the subscription since we'll need to hold it until
        // on_complete.
        micro_lock_endpoint(ep);
        ep->refs++;
        ep->sub = sub;
        micro_unlock_endpoint(ep);

        s = natsSubscription_SetOnCompleteCB(sub, micro_release_endpoint_when_unsubscribed, ep);
        if (s != NATS_OK)
        {
            // qore: not reached while the connection lock is held, as only a close of the subscription makes setting
            // the handler fail; the endpoint is not started, and the caller frees it with its subscription, whose
            // dispatcher thread could then still run _handle_request() with the endpoint as its closure (the
            // unpatched client never completed such an endpoint instead)
            micro_lock_endpoint(ep);
            ep->refs--;
            micro_unlock_endpoint(ep);
        }
    }
    else
    {
        natsSubscription_Destroy(sub); // likely always a no-op.
    }
    natsConn_Unlock(ep->m->nc);
]=])
    elseif(file STREQUAL "glib/glib_gc.c")
        _qore_nats_replace([=[#include "glibp.h"
]=] [=[#include "glibp.h"

// qore: a test hook called by the garbage collector thread when it ends; null unless a test sets it
void (*qore_nats_gc_thread_exit_hook)(void) = NULL;
]=])
        _qore_nats_replace([=[    natsMutex_Unlock(gc->lock);

    natsLib_Release();]=] [=[    natsMutex_Unlock(gc->lock);

    if (qore_nats_gc_thread_exit_hook != NULL)
        (*qore_nats_gc_thread_exit_hook)();

    natsLib_Release();]=])
        # the backport of upstream e35b7eb2 (nats-io/nats.c#1060), verbatim
        _qore_nats_replace("// Copyright 2015-2024 The NATS Authors" "// Copyright 2015-2026 The NATS Authors")
        _qore_nats_replace([=[    natsMutex_Lock(gc->lock);

    // We will signal only if the GC is in the condition wait.]=] [=[    natsMutex_Lock(gc->lock);

    // Objects added to the GC after its shutdown will never be freed.
    // Return false instead so the caller frees the object.
    if (gc->shutdown)
    {
        natsMutex_Unlock(gc->lock);
        return false;
    }

    // We will signal only if the GC is in the condition wait.]=])
    endif()
    string(SHA256 actual_patched_hash "${content}")
    if(NOT actual_patched_hash STREQUAL patched_hash)
        message(FATAL_ERROR "nats.c v${version} source ${file}: the patched content has the hash "
            "${actual_patched_hash}, not ${patched_hash}; update QORE_NATS_PATCHED_HASHES_${version} in "
            "cmake/NatsSourcePatches.cmake when the fixes change")
    endif()
    set(${out_var} "${content}" PARENT_SCOPE)
endfunction()
