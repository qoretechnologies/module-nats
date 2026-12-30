/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file nats-module.cpp nats module implementation */
/*
    Qore nats module

    Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#include "nats-module.h"
#include "QC_NatsConnection.h"
#include "QC_NatsSubscription.h"
#include "QC_JetStreamContext.h"
#include "QC_NatsKeyValueWatcher.h"
#include "QC_NatsKeyValueStore.h"
#include "QC_NatsMicroService.h"
#include "QC_NatsMicroGroup.h"
#include "QoreNatsMicroService.h"

#include <atomic>
#include <memory>
#include <new>

#ifdef DEBUG
#include <pthread.h>

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#endif

static void nats_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink);
static void nats_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink);
static void nats_module_delete();

// Defined in generated QC_NatsMsg.cpp
DLLLOCAL void init_NatsMsg_constants(QoreNamespace& ns);

// the module's namespace; purged when the module is deleted (see QoreModuleInfo::ns)
QoreNamespace NatsNs("Qore::Nats");

extern "C" DLLEXPORT void nats_qore_module_desc(QoreModuleInfo& mod_info) {
    mod_info.name = "nats";
    mod_info.version = QORE_NATS_MODULE_VERSION;
    mod_info.desc = "Qore NATS messaging module";
    mod_info.author = "Qore Technologies, s.r.o.";
    mod_info.url = "https://github.com/qoretechnologies/module-nats";
    mod_info.api_major = QORE_MODULE_API_MAJOR;
    mod_info.api_minor = QORE_MODULE_API_MINOR;
    mod_info.init = nats_module_init;
    mod_info.ns_init = nats_module_ns_init;
    mod_info.del = nats_module_delete;
#ifdef QORE_HAS_MODULE_NS_PURGE
    // the namespace is purged when the module is deleted, before the types are freed (see QoreModuleInfo::ns)
    mod_info.ns = &NatsNs;
#endif
    mod_info.license = QL_MIT;
    mod_info.license_str = "MIT";
}

// Global hashdecl pointers
const TypedHashDecl* hashdeclNatsTlsOptions = nullptr;
const TypedHashDecl* hashdeclNatsConnectionOptions = nullptr;
const TypedHashDecl* hashdeclNatsMsgInfo = nullptr;
const TypedHashDecl* hashdeclNatsStreamConfig = nullptr;
const TypedHashDecl* hashdeclNatsConsumerConfig = nullptr;
const TypedHashDecl* hashdeclNatsStreamInfo = nullptr;
const TypedHashDecl* hashdeclNatsConsumerInfo = nullptr;
const TypedHashDecl* hashdeclNatsPubAck = nullptr;
const TypedHashDecl* hashdeclNatsKVConfig = nullptr;
const TypedHashDecl* hashdeclNatsKVEntry = nullptr;
const TypedHashDecl* hashdeclNatsConnectionStats = nullptr;
const TypedHashDecl* hashdeclNatsConnectionInfo = nullptr;
const TypedHashDecl* hashdeclNatsJSMsgMetadata = nullptr;
const TypedHashDecl* hashdeclNatsJSPubOptions = nullptr;
const TypedHashDecl* hashdeclNatsJSAccountLimits = nullptr;
const TypedHashDecl* hashdeclNatsJSAccountInfo = nullptr;
const TypedHashDecl* hashdeclNatsJSSubOptions = nullptr;
const TypedHashDecl* hashdeclNatsSubscriptionStats = nullptr;
const TypedHashDecl* hashdeclNatsKVBucketStatus = nullptr;
const TypedHashDecl* hashdeclNatsKVWatchOptions = nullptr;
const TypedHashDecl* hashdeclNatsJSConsumerPauseResponse = nullptr;
const TypedHashDecl* hashdeclNatsMicroEndpointConfig = nullptr;
const TypedHashDecl* hashdeclNatsMicroServiceConfig = nullptr;
const TypedHashDecl* hashdeclNatsMicroEndpointInfo = nullptr;
const TypedHashDecl* hashdeclNatsMicroServiceInfo = nullptr;
const TypedHashDecl* hashdeclNatsMicroEndpointStats = nullptr;
const TypedHashDecl* hashdeclNatsMicroServiceStats = nullptr;

//! the process that loaded the module (see nats_module_delete())
static pid_t nats_module_pid = 0;

#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
//! true once the C client library has been used in the process (or in the parent of a child created with fork())
static std::atomic<bool> nats_library_opened{false};

//! the registration of nats_fork_child()
static QoreForkHandlerRegistration* nats_fork_reg = nullptr;

// runs in the child of fork(): once the C client library is open, its atexit() handler (natsLib_Destructor()) takes
// the library lock, which a thread of the client in the parent can hold when the process is copied, so that the
// child would wait forever when it exits; such a child ends without running exit-time handlers (see
// QoreForkHandler.h).  Takes no lock and allocates nothing.
static void nats_fork_child(void*) {
    if (nats_library_opened.load(std::memory_order_relaxed)) {
        qore_fork_child_exit_quickly();
    }
}
#endif

void nats_library_used() {
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
    nats_library_opened.store(true, std::memory_order_relaxed);
#endif
}

namespace {
//! A release that a thread of the C client could not do itself (see nats_defer_release())
struct NatsDeferredRelease {
    void (*release)(void*);
    void* arg;
    //! the process that queued it: a child process created with fork() leaves the releases of its parent as they
    //! are, as it does with the parent's connections (see NatsCreatorProcess)
    pid_t pid = getpid();
    NatsDeferredRelease* next = nullptr;
};

//! The releases that are queued, the last one first; a list without a lock, so that a thread of the C client that
//! queues one while the process ends or forks waits for nothing, and with no destructor, so that one that queues one
//! while the static destructors run finds the list
std::atomic<NatsDeferredRelease*> nats_deferred_releases{nullptr};
}

#ifdef DEBUG
static void nats_debug_note_deferred() noexcept;
#endif

void nats_defer_release(void (*release)(void*), void* arg) noexcept {
    NatsDeferredRelease* entry = new (std::nothrow) NatsDeferredRelease{release, arg};
    if (!entry) {
        // the data are left as they are: no thread that can release them can be told
        return;
    }
    entry->next = nats_deferred_releases.load(std::memory_order_relaxed);
    while (!nats_deferred_releases.compare_exchange_weak(entry->next, entry, std::memory_order_release,
            std::memory_order_relaxed)) {
    }
#ifdef DEBUG
    nats_debug_note_deferred();
#endif
}

void nats_run_deferred_releases() {
    NatsDeferredRelease* list = nats_deferred_releases.exchange(nullptr, std::memory_order_acquire);
    if (!list) {
        return;
    }
    // in the order in which they were queued
    NatsDeferredRelease* first = nullptr;
    while (list) {
        NatsDeferredRelease* next = list->next;
        list->next = first;
        first = list;
        list = next;
    }
    pid_t pid = getpid();
    while (first) {
        std::unique_ptr<NatsDeferredRelease> entry(first);
        first = first->next;
        if (entry->pid == pid) {
            try {
                entry->release(entry->arg);
            } catch (std::bad_alloc&) {
                // the release could not allocate what it needs (ex: the context of the data's Program): what it did
                // not release of this entry is left as it is, and the next entries are released
            }
        } else {
            // the parent's data, which the parent releases: in this process the memory is left as it is
            entry.release();
        }
    }
}

#ifdef DEBUG
// the state of the C client library (nats.c src/glib/glibp.h): its first member is the library lock, a natsMutex,
// which is a pthread_mutex_t on POSIX systems; not part of the client's public API
extern "C" void* nats_lib(void);

//! Debug-only: calls the code while the calling thread holds the C client's library lock
/** Lets the tests create a child process with fork() while another thread holds the lock, as a thread of the C
    client can when another thread forks: the lock stays held forever in the child.  DEBUG builds only.

    @throw NATS-DEBUG-ERROR the C client library has not been opened (no NATS object has been created)
*/
static QoreValue f_dbg_with_library_lock(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    const ResolvedCallReferenceNode* code = get_param_value(args, 0).get<const ResolvedCallReferenceNode>();
    pthread_mutex_t* lock = *static_cast<pthread_mutex_t**>(nats_lib());
    if (!lock) {
        xsink->raiseException("NATS-DEBUG-ERROR", "the NATS C client library has not been opened");
        return QoreValue();
    }
    pthread_mutex_lock(lock);
    ON_BLOCK_EXIT(pthread_mutex_unlock, lock);
    return code->execValue(nullptr, xsink);
}
#endif

#ifdef DEBUG
// the test hook of the module's patched copy of the C client (cmake/NatsSourcePatches.cmake), called by
// micro_start_endpoint() when an endpoint is subscribed, before its completion handler is set; an unpatched client
// does not define it, and the weak reference is then null
extern "C" {
extern void (*qore_nats_micro_endpoint_subscribed_hook)(natsConnection* nc, const char* subject)
    __attribute__((weak));
}

// the test hook of the module's patched copy of the C client called when the garbage collector thread ends
extern "C" {
extern void (*qore_nats_gc_thread_exit_hook)(void) __attribute__((weak));
}

// the C client's thread API (nats.c src/natsp.h; a natsThread is a pthread_t on POSIX systems); not part of the
// client's public API: a thread that it creates holds a reference to the library
extern "C" {
typedef pthread_t natsThread;
typedef void (*natsThreadCb)(void* arg);
natsStatus natsThread_Create(natsThread** t, natsThreadCb cb, void* arg);
void natsThread_Join(natsThread* t);
void natsThread_Destroy(natsThread* t);
}

// the C client's garbage collector (nats.c src/gc.h); not part of the client's public API
extern "C" {
typedef void (*nats_FreeObjectCb)(void* object);
struct natsGCItem {
    natsGCItem* next;
    nats_FreeObjectCb freeCb;
};
bool natsGC_collect(natsGCItem* item);
}

namespace {
//! Debug-only state of the late garbage collection; see f_dbg_gc_free_after_collector_exit()
struct DebugLateFree {
    std::mutex m;
    std::condition_variable cond;
    //! set when the test object is given to the collector after its thread ended
    bool armed = false;
    //! set when the garbage collector thread ended
    bool collector_ended = false;
    //! the C client thread that gives the object to the collector; joined when the library is closed
    natsThread* thread = nullptr;
    //! the garbage collected object, which reports that it was freed
    natsGCItem item = {nullptr, nullptr};
    //! set when the client freed the object
    std::atomic<bool> freed{false};
};

// never destroyed: a thread of the client can use it while the process exits
DebugLateFree& debug_late_free = *new DebugLateFree;

// the free function of the test object; called by the client
void debug_late_free_item(void*) {
    debug_late_free.freed.store(true);
}

// runs on the garbage collector thread when it ends
void debug_gc_thread_exit() {
    std::lock_guard<std::mutex> lock(debug_late_free.m);
    debug_late_free.collector_ended = true;
    debug_late_free.cond.notify_all();
}

// a C client thread, which holds a reference to the library, so that the library waits for it when it is closed:
// gives the test object to the collector after the collector thread ended, as a subscription thread of the client
// can when the library is closed
void debug_late_free_thread(void*) {
    {
        std::unique_lock<std::mutex> lock(debug_late_free.m);
        debug_late_free.cond.wait(lock, [] { return debug_late_free.collector_ended; });
    }
    if (!natsGC_collect(&debug_late_free.item)) {
        // the patched client (upstream nats.c #1060) refuses objects once the library is shutting down, so that the
        // caller frees them, as natsMsg_Destroy() does; an unpatched client takes the object, which is then lost (an
        // older version of the module's fixes took it and freed it when the library was freed)
        debug_late_free_item(&debug_late_free.item);
    }
}
}

//! Debug-only: gives a garbage collected object to the C client's collector after its thread ended, at exit
/** The object is freed only with the patched client, whose collector refuses objects once the library is shutting
    down, so that the caller frees them (upstream nats.c #1060); when the module is deleted, it writes to stderr
    whether the object was freed:
    \c "nats debug: the late garbage was freed" or \c "... was lost"

    @return \c True: the object is given to the collector when the library is closed

    @throw NATS-DEBUG-ERROR the C client is not the module's patched copy, or the thread cannot be created
*/
static QoreValue f_dbg_gc_free_after_collector_exit(const QoreListNode* args, RuntimeConfig& rc,
        ExceptionSink* xsink) {
    if (!&qore_nats_gc_thread_exit_hook) {
        xsink->raiseException("NATS-DEBUG-ERROR", "the NATS C client is not the module's patched copy");
        return QoreValue();
    }
    std::lock_guard<std::mutex> lock(debug_late_free.m);
    if (debug_late_free.armed) {
        xsink->raiseException("NATS-DEBUG-ERROR", "an object is already given to the collector after it ends");
        return QoreValue();
    }
    // the library is opened if no NATS object has been created yet
    nats_library_used();
    natsStatus s = nats_Open(-1);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-DEBUG-ERROR", s, "failed to open the NATS C client library");
        return QoreValue();
    }
    debug_late_free.item.freeCb = debug_late_free_item;
    qore_nats_gc_thread_exit_hook = debug_gc_thread_exit;
    s = natsThread_Create(&debug_late_free.thread, debug_late_free_thread, nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-DEBUG-ERROR", s, "failed to create a thread");
        return QoreValue();
    }
    debug_late_free.armed = true;
    return true;
}

namespace {
//! Debug-only state of the endpoint subscription hook; see f_dbg_micro_endpoint_subscribed_hook()
struct DebugEndpointHook {
    std::mutex m;
    std::condition_variable cond;
    //! the subject of the endpoint whose subscription triggers the hook
    std::string subject;
    bool armed = false;
    //! the hook ran
    bool triggered = false;
    //! the closing thread checked the connection lock
    bool checked = false;
    //! the closing thread found the connection lock held by the subscribing thread
    bool lock_held = false;
    //! the closing thread ended
    bool closer_done = false;
    //! the thread that closes the connection
    std::thread closer;
};

//! the time limit of the hook's waits for its closing thread, which only keeps a regression from hanging a test
constexpr std::chrono::seconds debug_hook_timeout(30);

// never destroyed: the closing thread can still run (and is detached) when the process exits
DebugEndpointHook& debug_endpoint_hook = *new DebugEndpointHook;

// runs on the thread that subscribes an endpoint: a close by the C client (as when the server is gone) is started
// in another thread, which first checks if it can take the connection lock (the patched client holds it from the
// subscription until the completion handler is set), then closes the connection; the hook returns when the check is
// made, and, if the lock was free, when the connection is closed
void debug_endpoint_subscribed(natsConnection* nc, const char* subject) {
    std::unique_lock<std::mutex> lock(debug_endpoint_hook.m);
    if (!debug_endpoint_hook.armed || debug_endpoint_hook.subject != subject) {
        return;
    }
    debug_endpoint_hook.armed = false;
    debug_endpoint_hook.triggered = true;
    debug_endpoint_hook.closer = std::thread([nc] () {
        // the first member of a natsConnection is its (recursive) lock, a natsMutex, which is a pthread_mutex_t on
        // POSIX systems; not part of the client's public API
        pthread_mutex_t* conn_lock = *reinterpret_cast<pthread_mutex_t**>(nc);
        bool held = pthread_mutex_trylock(conn_lock) != 0;
        if (held) {
            std::lock_guard<std::mutex> l(debug_endpoint_hook.m);
            debug_endpoint_hook.lock_held = true;
            debug_endpoint_hook.checked = true;
            debug_endpoint_hook.cond.notify_all();
            // the close takes the lock when the subscribing thread releases it
        } else {
            pthread_mutex_unlock(conn_lock);
        }
        if (getenv("QORE_NATS_DEBUG_HOOK_CLOSER_HANGS")) {
            // only to check the failure path of a test: the close does not return
            std::unique_lock<std::mutex> l(debug_endpoint_hook.m);
            debug_endpoint_hook.checked = true;
            debug_endpoint_hook.cond.notify_all();
            debug_endpoint_hook.cond.wait(l, [] { return false; });
        }
        natsConnection_Close(nc);
        std::lock_guard<std::mutex> l(debug_endpoint_hook.m);
        debug_endpoint_hook.checked = true;
        debug_endpoint_hook.closer_done = true;
        debug_endpoint_hook.cond.notify_all();
    });
    // if the close does not return (a regression), the subscription goes on, and disarming the hook reports it
    debug_endpoint_hook.cond.wait_for(lock, debug_hook_timeout, [] { return debug_endpoint_hook.checked; });
}
}

//! Debug-only: arms or disarms the endpoint subscription hook of the patched C client
/** @param subject the subject of the endpoint whose subscription closes the connection in another thread, as the C
    client does when the server is gone; with no argument, the hook is disarmed and the closing thread is joined

    @return with no argument: \c True if the closing thread found the connection lock held while the endpoint was
    subscribed, \c False if it closed the connection between the subscription and the setting of its completion
    handler, or \c NOTHING if the hook did not run

    @throw NATS-DEBUG-ERROR the C client is not the module's patched copy
*/
static QoreValue f_dbg_micro_endpoint_subscribed_hook(const QoreListNode* args, RuntimeConfig& rc,
        ExceptionSink* xsink) {
    if (!&qore_nats_micro_endpoint_subscribed_hook) {
        xsink->raiseException("NATS-DEBUG-ERROR", "the NATS C client is not the module's patched copy");
        return QoreValue();
    }
    const QoreStringNode* subject = get_param_value(args, 0).get<const QoreStringNode>();
    if (subject) {
        std::lock_guard<std::mutex> lock(debug_endpoint_hook.m);
        if (debug_endpoint_hook.closer.joinable()) {
            xsink->raiseException("NATS-DEBUG-ERROR", "the closing thread of the previous use of the hook was not "
                "joined: disarm the hook first");
            return QoreValue();
        }
        debug_endpoint_hook.subject = subject->c_str();
        debug_endpoint_hook.armed = true;
        debug_endpoint_hook.triggered = false;
        debug_endpoint_hook.checked = false;
        debug_endpoint_hook.lock_held = false;
        debug_endpoint_hook.closer_done = false;
        qore_nats_micro_endpoint_subscribed_hook = debug_endpoint_subscribed;
        return QoreValue();
    }
    std::thread closer;
    bool triggered, held;
    {
        std::unique_lock<std::mutex> lock(debug_endpoint_hook.m);
        debug_endpoint_hook.armed = false;
        if (debug_endpoint_hook.closer.joinable()
            && !debug_endpoint_hook.cond.wait_for(lock, debug_hook_timeout,
                [] { return debug_endpoint_hook.closer_done; })) {
            // the thread is detached, as its close does not return (it still uses the hook's state, which is never
            // destroyed); the process cannot end normally
            debug_endpoint_hook.closer.detach();
            xsink->raiseException("NATS-DEBUG-ERROR", "the closing thread of the hook did not end within %d "
                "seconds: its close of the connection does not return", (int)debug_hook_timeout.count());
            return QoreValue();
        }
        closer.swap(debug_endpoint_hook.closer);
        triggered = debug_endpoint_hook.triggered;
        held = debug_endpoint_hook.lock_held;
    }
    if (closer.joinable()) {
        // the thread has ended its work
        closer.join();
    }
    return triggered ? QoreValue(held) : QoreValue();
}

//! Debug-only: makes the next microservice creation close its connection after cnats created the service
static QoreValue f_dbg_micro_close_after_create(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    QoreNatsMicroService::setDebugCloseAfterCreate(get_param_value(args, 0).getAsBool());
    return QoreValue();
}

//! Debug-only: sets the code that a close of a connection calls when it starts waiting for its microservices
/** The code gets a bool: \c True if the close waits for a done handler; no argument clears the code
*/
static QoreValue f_dbg_micro_close_wait_hook(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    const ResolvedCallReferenceNode* code = get_param_value(args, 0).get<const ResolvedCallReferenceNode>();
    NatsMicroServiceTracker::setDebugWaitHook(code ? code->refRefSelf() : nullptr, xsink);
    return QoreValue();
}

std::atomic<bool> nats_debug_refuse_registration{false};

namespace {
//! Debug-only state of the deferred releases and of the closed callback hook; see dbg_hold_closed_callback()
struct DebugReleaseHook {
    std::mutex m;
    std::condition_variable cond;
    //! the releases queued by nats_defer_release() in the process
    int deferred = 0;
    //! the closed callback waits for the end of the process
    bool hold = false;
    //! the end of the process has begun: a held closed callback goes on
    bool go = false;
    //! the closed callbacks that started and that ended
    int begun = 0;
    int ended = 0;
};

// never destroyed: a thread of the C client can use it while the process ends
DebugReleaseHook& debug_release_hook = *new DebugReleaseHook;

// the process-end callback of dbg_hold_closed_callback(): lets the held closed callback go on, waits for it to end,
// and reports the result on stderr, as no Qore code can run here
void debug_closed_callback_process_end(qore_process_end_e reason, void*) {
    std::unique_lock<std::mutex> lock(debug_release_hook.m);
    debug_release_hook.go = true;
    debug_release_hook.cond.notify_all();
    // less than the 10 seconds that Qore waits for the callbacks of another thread
    bool ended = debug_release_hook.cond.wait_for(lock, std::chrono::seconds(8),
        [] { return debug_release_hook.ended >= debug_release_hook.begun && debug_release_hook.begun; });
    fprintf(stderr, "nats debug: process end (%s): closed callback %s, deferred releases: %d\n",
        reason == QPE_EXIT ? "exit" : (reason == QPE_QUICK_EXIT ? "quick exit" : "cleanup"),
        ended ? "ended" : "not ended", debug_release_hook.deferred);
}
}

static void nats_debug_note_deferred() noexcept {
    std::lock_guard<std::mutex> lock(debug_release_hook.m);
    ++debug_release_hook.deferred;
    debug_release_hook.cond.notify_all();
}

void nats_debug_closed_callback_begin() {
    std::unique_lock<std::mutex> lock(debug_release_hook.m);
    ++debug_release_hook.begun;
    debug_release_hook.cond.notify_all();
    if (debug_release_hook.hold) {
        // only a guard against a hang of a test, never an expected time
        debug_release_hook.cond.wait_for(lock, debug_hook_timeout, [] { return debug_release_hook.go; });
    }
}

void nats_debug_closed_callback_end() {
    std::lock_guard<std::mutex> lock(debug_release_hook.m);
    ++debug_release_hook.ended;
    debug_release_hook.cond.notify_all();
}

//! Debug-only: makes the registration of the threads of the C client fail, as Qore refuses it while exit() ends the
//! process; see NatsThreadRegistration
static QoreValue f_dbg_refuse_thread_registration(const QoreListNode* args, RuntimeConfig& rc,
        ExceptionSink* xsink) {
    nats_debug_refuse_registration.store(get_param_value(args, 0).getAsBool(), std::memory_order_relaxed);
    return QoreValue();
}

//! Debug-only: waits until the releases that threads of the C client queued in the process are at least \a count
/** @return the number queued in the process; less than \a count if the wait timed out
*/
static QoreValue f_dbg_wait_deferred_releases(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    int count = (int)get_param_value(args, 0).getAsBigInt();
    int64 timeout_ms = get_param_value(args, 1).getAsBigInt();
    std::unique_lock<std::mutex> lock(debug_release_hook.m);
    debug_release_hook.cond.wait_for(lock, std::chrono::milliseconds(timeout_ms),
        [count] { return debug_release_hook.deferred >= count; });
    return debug_release_hook.deferred;
}

//! Debug-only: holds the closed callbacks of connections until the process ends or dbg_release_closed_callback()
/** @param until_exit if \c True (the default), a process-end callback lets them go on when the process ends (exit()
    or the end of the script), waits for them and reports on stderr whether they ended and how many releases were
    queued; if \c False, they go on when dbg_release_closed_callback() is called
*/
static QoreValue f_dbg_hold_closed_callback(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    QoreValue v = get_param_value(args, 0);
    bool until_exit = v.isNothing() ? true : v.getAsBool();
    {
        std::lock_guard<std::mutex> lock(debug_release_hook.m);
        if (debug_release_hook.hold) {
            xsink->raiseException("NATS-DEBUG-ERROR", "the closed callbacks are held already");
            return QoreValue();
        }
        debug_release_hook.hold = true;
        debug_release_hook.go = false;
    }
    if (until_exit && qore_register_process_end_callback(debug_closed_callback_process_end, nullptr) < 0) {
        xsink->raiseException("NATS-DEBUG-ERROR", "the process-end callback cannot be registered");
    }
    return QoreValue();
}

//! Debug-only: lets the closed callbacks that dbg_hold_closed_callback() holds go on, and holds no more
static QoreValue f_dbg_release_closed_callback(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    std::lock_guard<std::mutex> lock(debug_release_hook.m);
    debug_release_hook.hold = false;
    debug_release_hook.go = true;
    debug_release_hook.cond.notify_all();
    return QoreValue();
}
#endif

static void nats_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink) {
    nats_module_pid = getpid();
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
    // registered in the initialization function, as fork handlers must be; nothing below fails, so it is removed
    // only when the module is deleted
    nats_fork_reg = qore_register_fork_handler(QFR_MODULE_LEAF, "nats_exit", nullptr, nullptr, nats_fork_child,
        nullptr);
    if (!nats_fork_reg) {
        xsink.outOfMemory();
        return;
    }
#endif

    // Initialize constants
    init_NatsMsg_constants(NatsNs);

    // Initialize Phase 2 hashdecls (Core NATS)
    hashdeclNatsTlsOptions = init_hashdecl_NatsTlsOptions(NatsNs);
    hashdeclNatsConnectionOptions = init_hashdecl_NatsConnectionOptions(NatsNs);
    hashdeclNatsMsgInfo = init_hashdecl_NatsMsgInfo(NatsNs);

    // Initialize Phase 3 hashdecls (JetStream) - must be before classes that reference them
    hashdeclNatsStreamConfig = init_hashdecl_NatsStreamConfig(NatsNs);
    hashdeclNatsConsumerConfig = init_hashdecl_NatsConsumerConfig(NatsNs);
    hashdeclNatsStreamInfo = init_hashdecl_NatsStreamInfo(NatsNs);
    hashdeclNatsConsumerInfo = init_hashdecl_NatsConsumerInfo(NatsNs);
    hashdeclNatsPubAck = init_hashdecl_NatsPubAck(NatsNs);
    hashdeclNatsKVConfig = init_hashdecl_NatsKVConfig(NatsNs);
    hashdeclNatsKVEntry = init_hashdecl_NatsKVEntry(NatsNs);

    // Initialize Phase 4 hashdecls (Connection introspection)
    hashdeclNatsConnectionStats = init_hashdecl_NatsConnectionStats(NatsNs);
    hashdeclNatsConnectionInfo = init_hashdecl_NatsConnectionInfo(NatsNs);

    // Initialize Phase 5 hashdecls (JetStream metadata and publish options)
    hashdeclNatsJSMsgMetadata = init_hashdecl_NatsJSMsgMetadata(NatsNs);
    hashdeclNatsJSPubOptions = init_hashdecl_NatsJSPubOptions(NatsNs);
    hashdeclNatsJSAccountLimits = init_hashdecl_NatsJSAccountLimits(NatsNs);
    hashdeclNatsJSAccountInfo = init_hashdecl_NatsJSAccountInfo(NatsNs);
    hashdeclNatsJSSubOptions = init_hashdecl_NatsJSSubOptions(NatsNs);

    // Initialize Phase 4 hashdecls (Monitoring & Statistics)
    hashdeclNatsSubscriptionStats = init_hashdecl_NatsSubscriptionStats(NatsNs);
    hashdeclNatsKVBucketStatus = init_hashdecl_NatsKVBucketStatus(NatsNs);
    hashdeclNatsKVWatchOptions = init_hashdecl_NatsKVWatchOptions(NatsNs);
    hashdeclNatsJSConsumerPauseResponse = init_hashdecl_NatsJSConsumerPauseResponse(NatsNs);

    // Initialize Phase 7 hashdecls (Microservices)
    hashdeclNatsMicroEndpointConfig = init_hashdecl_NatsMicroEndpointConfig(NatsNs);
    hashdeclNatsMicroServiceConfig = init_hashdecl_NatsMicroServiceConfig(NatsNs);
    hashdeclNatsMicroEndpointInfo = init_hashdecl_NatsMicroEndpointInfo(NatsNs);
    hashdeclNatsMicroServiceInfo = init_hashdecl_NatsMicroServiceInfo(NatsNs);
    hashdeclNatsMicroEndpointStats = init_hashdecl_NatsMicroEndpointStats(NatsNs);
    hashdeclNatsMicroServiceStats = init_hashdecl_NatsMicroServiceStats(NatsNs);

    // Initialize classes in dependency order:
    // NatsSubscription has no class deps
    NatsNs.addSystemClass(initNatsSubscriptionClass(NatsNs));
    // NatsKeyValueWatcher has no class deps
    NatsNs.addSystemClass(initNatsKeyValueWatcherClass(NatsNs));
    // NatsKeyValueStore depends on NatsKeyValueWatcher (watch methods return it)
    NatsNs.addSystemClass(initNatsKeyValueStoreClass(NatsNs));
    // JetStreamContext depends on NatsSubscription, NatsKeyValueStore
    NatsNs.addSystemClass(initJetStreamContextClass(NatsNs));
    // NatsMicroGroup has no class deps
    NatsNs.addSystemClass(initNatsMicroGroupClass(NatsNs));
    // NatsMicroService depends on NatsMicroGroup (addGroup returns it)
    NatsNs.addSystemClass(initNatsMicroServiceClass(NatsNs));
    // NatsConnection depends on NatsSubscription, JetStreamContext, NatsMicroService
    NatsNs.addSystemClass(initNatsConnectionClass(NatsNs));

#ifdef DEBUG
    NatsNs.addBuiltinVariant("dbg_with_library_lock", f_dbg_with_library_lock, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
        autoTypeInfo, 1, codeTypeInfo, QORE_PARAM_NO_ARG, "code");
    NatsNs.addBuiltinVariant("dbg_micro_endpoint_subscribed_hook", f_dbg_micro_endpoint_subscribed_hook,
        QCF_NO_FLAGS, QDOM_THREAD_CONTROL, autoTypeInfo, 1, stringOrNothingTypeInfo, QORE_PARAM_NO_ARG, "subject");
    NatsNs.addBuiltinVariant("dbg_gc_free_after_collector_exit", f_dbg_gc_free_after_collector_exit,
        QCF_NO_FLAGS, QDOM_THREAD_CONTROL, autoTypeInfo, 0);
    NatsNs.addBuiltinVariant("dbg_micro_close_after_create", f_dbg_micro_close_after_create, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, autoTypeInfo, 1, boolTypeInfo, QORE_PARAM_NO_ARG, "enable");
    NatsNs.addBuiltinVariant("dbg_refuse_thread_registration", f_dbg_refuse_thread_registration, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, autoTypeInfo, 1, boolTypeInfo, QORE_PARAM_NO_ARG, "refuse");
    NatsNs.addBuiltinVariant("dbg_wait_deferred_releases", f_dbg_wait_deferred_releases, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, bigIntTypeInfo, 2, bigIntTypeInfo, QORE_PARAM_NO_ARG, "count", bigIntTypeInfo,
        QORE_PARAM_NO_ARG, "timeout_ms");
    NatsNs.addBuiltinVariant("dbg_hold_closed_callback", f_dbg_hold_closed_callback, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, autoTypeInfo, 1, softBoolOrNothingTypeInfo, QORE_PARAM_NO_ARG, "until_exit");
    NatsNs.addBuiltinVariant("dbg_release_closed_callback", f_dbg_release_closed_callback, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, autoTypeInfo, 0);
    NatsNs.addBuiltinVariant("dbg_micro_close_wait_hook", f_dbg_micro_close_wait_hook, QCF_NO_FLAGS,
        QDOM_THREAD_CONTROL, autoTypeInfo, 1, codeOrNothingTypeInfo, QORE_PARAM_NO_ARG, "code");
#endif
}

static void nats_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink) {
    qns->addNamespace(NatsNs.copy());
}

static void nats_module_delete() {
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
    qore_unregister_fork_handler(nats_fork_reg);
    nats_fork_reg = nullptr;
#endif
    // in a child process created with fork(), the threads of the C client library, if the parent opened it, exist
    // only in the parent: closing the library would join them and wait forever, so it is left as it is, and its
    // threads, if the child opened it, end with the process (see NatsCreatorProcess)
    if (getpid() != nats_module_pid) {
        return;
    }
    // nats.c library cleanup; wait for async operations to finish
    natsStatus close_status = nats_CloseAndWait(5000);
    // what threads of the C client could not release, as Qore refused to register them, is released here, on the
    // thread that deletes the module
    nats_run_deferred_releases();
#ifdef DEBUG
    if (debug_late_free.armed) {
        // see f_dbg_gc_free_after_collector_exit(); the object is freed, if at all, by the thread that gives it to
        // the collector, which the close waits for, and which a timeout of the close does not tell
        if (close_status == NATS_TIMEOUT) {
            fprintf(stderr, "nats debug: the library was not closed within 5 seconds\n");
        } else if (close_status != NATS_OK) {
            // the library was not closed (its collector thread did not end), so the thread still waits for it
            fprintf(stderr, "nats debug: the library could not be closed: %s\n", natsStatus_GetText(close_status));
        } else {
            fprintf(stderr, "nats debug: the late garbage was %s\n", debug_late_free.freed.load() ? "freed" : "lost");
            // the close waited for the thread's reference to the library, which it releases just before it ends;
            // joined here, so that it has ended (and its resources were freed) before the process exits
            natsThread* t;
            {
                std::lock_guard<std::mutex> lock(debug_late_free.m);
                t = debug_late_free.thread;
                debug_late_free.thread = nullptr;
            }
            if (t) {
                natsThread_Join(t);
                natsThread_Destroy(t);
            }
        }
    }
#else
    (void)close_status;
#endif
}
