# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# The fixes that the module applies to the pinned nats.c v3.12.0 sources; used by PrepareNatsSources.cmake for the
# bundled copy (private copies of the files) and by PatchNatsSources.cmake for a checkout that is built and installed
# (the CI jobs).  Each file is checked against the hash of the pinned release, so that a new release is reviewed.
#
# - msg.c, url.c, util.c, glib/glib_last_error.c: const is preserved through read-only searches with glibc's
#   type-generic string functions; URL/header tokenization operates on owned, mutable buffers.
# - micro_endpoint.c: micro_start_endpoint() holds the connection lock from the subscription of an endpoint until its
#   completion handler is set, so that a close of the connection (also one by the client itself, when the server is
#   gone) cannot close the subscription in between: cnats ignored the failure to set the handler, and the endpoint,
#   and so its service, never completed (qore#7877).  It also calls a test hook there (null unless a test sets it).
# - glib/glib_gc.c: nats_freeGC() frees the objects that were collected after the garbage collector thread ended:
#   nats_closeLib() joins the thread before it waits for the threads that still hold references to the library, and
#   a subscription that such a thread released then was lost (qore#7877).  It also calls a test hook when the
#   collector thread ends (null unless a test sets it).

set(QORE_NATS_PATCHED_FILES msg.c url.c util.c glib/glib_last_error.c micro_endpoint.c glib/glib_gc.c)
set(QORE_NATS_PATCHED_HASHES
    4b9048fefb1358976d1ab4ac556713999cd4818bb2728da9215bb93bfee6e2a2
    f76aeb81995684cf6332070d09bad1562f8d4f6dd26d27f8a50603555cbcd6eb
    65bcdc9e4d19ca1fb7ee6b83dc3a9fb3aac84868a4441164eef21f74e1c96086
    8b5829462bb217f4e24dc50fcc55d70aa57ed9843865ad63ffceaa3087306ea0
    d516f7d2802a515dfa26ec4585af7956d9326e112370d7750bae778693c1f5c1
    de5b79cbb1beb77b6771a0ba55d668143359247f0141e22b02d6ca09d85fb411)

# replaces text that must be there
macro(_qore_nats_replace from to)
    string(FIND "${content}" "${from}" _qore_nats_pos)
    if(_qore_nats_pos EQUAL -1)
        message(FATAL_ERROR "nats.c source ${file}: the text to patch was not found: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" content "${content}")
endmacro()

# reads the pinned source file <source_dir>/src/<file>, checks its hash and sets <out_var> to the patched content
function(qore_patch_nats_source source_dir file hash out_var)
    set(original "${source_dir}/src/${file}")
    file(SHA256 "${original}" actual_hash)
    if(NOT actual_hash STREQUAL hash)
        message(FATAL_ERROR "nats.c v3.12.0 source changed: ${file}; review the fixes in cmake/NatsSourcePatches.cmake")
    endif()
    file(READ "${original}" content)
    if(file STREQUAL "msg.c")
        _qore_nats_replace("strchr((const char*) ptr, (int) ':')" "strchr(ptr, (int) ':')")
    elseif(file STREQUAL "url.c")
        # Both pointers address the mutable allocation returned by nats_Trim.
        _qore_nats_replace("strrchr(host, ']')" "strrchr((char*) host, ']')")
        _qore_nats_replace("strchr(port, '/')" "strchr((char*) port, '/')")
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
        _qore_nats_replace([=[    natsGCList *gc = &(lib->gc);

    natsThread_Destroy(gc->thread);]=] [=[    natsGCList *gc = &(lib->gc);
    natsGCItem *item;
    natsGCItem *list;

    // qore: the objects collected after the collector thread ended (nats_closeLib() joins it before it waits for the
    // threads that hold references to the library, which can still release objects) are freed here, when no
    // other thread uses the library
    natsMutex_Lock(gc->lock);
    list = gc->head;
    gc->head = NULL;
    natsMutex_Unlock(gc->lock);
    while ((item = list) != NULL)
    {
        list = item->next;
        item->next = NULL;
        (*(item->freeCb))((void*) item);
    }

    natsThread_Destroy(gc->thread);]=])
    endif()
    set(${out_var} "${content}" PARENT_SCOPE)
endfunction()
