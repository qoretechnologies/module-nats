/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file nats-module.h nats module header file */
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

#ifndef _QORE_NATS_MODULE_H
#define _QORE_NATS_MODULE_H

#include <qore/Qore.h>
#include <qore/QoreSandboxManager.h>
#include <qore/qore_thread.h>

#include <nats/nats.h>

#include <unistd.h>

#include <atomic>

#ifdef DEBUG
//! Debug-only: makes NatsThreadRegistration refuse the threads of the C client, as Qore does while exit() ends the
//! process (see dbg_refuse_thread_registration())
DLLLOCAL extern std::atomic<bool> nats_debug_refuse_registration;

//! Debug-only: called by the closed callback of a connection when it starts (see dbg_hold_closed_callback())
DLLLOCAL void nats_debug_closed_callback_begin();

//! Debug-only: called by the closed callback of a connection when it ends (see dbg_hold_closed_callback())
DLLLOCAL void nats_debug_closed_callback_end();
#endif

//! The process that created a native NATS object
/** A child process created with fork() runs only the thread that called fork(): the threads of the C client (its
    library threads, and the read loop, flusher and reconnect threads of each connection) remain in the parent, and
    the child shares each connection's socket with the parent.  Releasing a native object of the parent in the child
    would wait forever for those threads (the client joins them) or write to the parent's connection, so a child
    abandons them; their memory is released with the process.
*/
class NatsCreatorProcess {
public:
    //! returns true in a child process created with fork() after the object was created
    DLLLOCAL bool isForkedChild() const {
        return getpid() != pid;
    }

private:
    const pid_t pid = getpid();
};

//! Records that the C client library is used in this process (see nats-module.cpp)
/** Called before the module's first call of the C client for a connection, which opens the library
*/
DLLLOCAL void nats_library_used();

//! Registers a thread of the C client with Qore for the life of the object, unless it is a Qore thread already
/** Qore refuses the registration while exit() ends the process (see q_register_foreign_thread()) and when no thread
    number is free: a thread whose registration was refused must not use Qore data, enter a Program or release a
    value, and the code that uses this class checks it first
*/
class NatsThreadRegistration {
public:
    DLLLOCAL NatsThreadRegistration() : rc(q_register_foreign_thread()) {
#ifdef DEBUG
        if (rc == QFT_OK && nats_debug_refuse_registration.load(std::memory_order_relaxed)) {
            // as Qore refuses it: the thread was not a Qore thread
            q_deregister_foreign_thread();
            rc = QFT_ERROR;
        }
#endif
    }

    DLLLOCAL ~NatsThreadRegistration() {
        if (rc == QFT_OK) {
            q_deregister_foreign_thread();
        }
    }

    //! Returns true if the thread can use Qore: it was registered here or was a Qore thread before
    DLLLOCAL explicit operator bool() const {
        return rc != QFT_ERROR;
    }

    DLLLOCAL NatsThreadRegistration(const NatsThreadRegistration&) = delete;
    DLLLOCAL NatsThreadRegistration& operator=(const NatsThreadRegistration&) = delete;

private:
    int rc;
};

//! Queues the release of Qore data that a thread of the C client could not do itself (see NatsThreadRegistration)
/** The release runs on a Qore thread later: when the next connection is made (nats_run_deferred_releases()) or when
    the module is deleted.  When exit() ends the process, which runs neither, it is left as it is, as the rest of the
    memory of the process.  Takes no lock and never throws: if the entry cannot be allocated, the data are left as
    they are.

    @param release the release, called with \a arg; it runs on a Qore thread and sets up the Program and the sandbox
    of its data itself
    @param arg the data to release
*/
DLLLOCAL void nats_defer_release(void (*release)(void* arg), void* arg) noexcept;

//! Runs the releases that nats_defer_release() queued; called on a Qore thread that holds no lock of the module
DLLLOCAL void nats_run_deferred_releases();

// Forward declarations
class QoreNatsConnection;
class QoreNatsSubscription;
class QoreNatsJetStream;
class QoreNatsKVStore;
class QoreNatsKVWatcher;
class QoreNatsMicroService;
class QoreNatsMicroGroup;

// Hashdecl init functions (generated by QPP)
DLLLOCAL TypedHashDecl* init_hashdecl_NatsTlsOptions(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsConnectionOptions(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMsgInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsStreamConfig(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsConsumerConfig(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsStreamInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsConsumerInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsPubAck(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsKVConfig(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsKVEntry(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsConnectionStats(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsConnectionInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSMsgMetadata(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSPubOptions(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSAccountLimits(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSAccountInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSSubOptions(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsSubscriptionStats(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsKVBucketStatus(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsKVWatchOptions(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsJSConsumerPauseResponse(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroEndpointConfig(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroServiceConfig(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroEndpointInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroServiceInfo(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroEndpointStats(QoreNamespace& ns);
DLLLOCAL TypedHashDecl* init_hashdecl_NatsMicroServiceStats(QoreNamespace& ns);

// Global hashdecl pointers (initialized in nats-module.cpp)
extern const TypedHashDecl* hashdeclNatsTlsOptions;
extern const TypedHashDecl* hashdeclNatsConnectionOptions;
extern const TypedHashDecl* hashdeclNatsMsgInfo;
extern const TypedHashDecl* hashdeclNatsStreamConfig;
extern const TypedHashDecl* hashdeclNatsConsumerConfig;
extern const TypedHashDecl* hashdeclNatsStreamInfo;
extern const TypedHashDecl* hashdeclNatsConsumerInfo;
extern const TypedHashDecl* hashdeclNatsPubAck;
extern const TypedHashDecl* hashdeclNatsKVConfig;
extern const TypedHashDecl* hashdeclNatsKVEntry;
extern const TypedHashDecl* hashdeclNatsConnectionStats;
extern const TypedHashDecl* hashdeclNatsConnectionInfo;
extern const TypedHashDecl* hashdeclNatsJSMsgMetadata;
extern const TypedHashDecl* hashdeclNatsJSPubOptions;
extern const TypedHashDecl* hashdeclNatsJSAccountLimits;
extern const TypedHashDecl* hashdeclNatsJSAccountInfo;
extern const TypedHashDecl* hashdeclNatsJSSubOptions;
extern const TypedHashDecl* hashdeclNatsSubscriptionStats;
extern const TypedHashDecl* hashdeclNatsKVBucketStatus;
extern const TypedHashDecl* hashdeclNatsKVWatchOptions;
extern const TypedHashDecl* hashdeclNatsJSConsumerPauseResponse;
extern const TypedHashDecl* hashdeclNatsMicroEndpointConfig;
extern const TypedHashDecl* hashdeclNatsMicroServiceConfig;
extern const TypedHashDecl* hashdeclNatsMicroEndpointInfo;
extern const TypedHashDecl* hashdeclNatsMicroServiceInfo;
extern const TypedHashDecl* hashdeclNatsMicroEndpointStats;
extern const TypedHashDecl* hashdeclNatsMicroServiceStats;

// Class init functions (generated by QPP)
DLLLOCAL QoreClass* initNatsConnectionClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initNatsSubscriptionClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initJetStreamContextClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initNatsKeyValueWatcherClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initNatsKeyValueStoreClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initNatsMicroServiceClass(QoreNamespace& ns);
DLLLOCAL QoreClass* initNatsMicroGroupClass(QoreNamespace& ns);

// Class pointers
extern QoreClass* QC_NATSCONNECTION;
extern qore_classid_t CID_NATSCONNECTION;
extern QoreClass* QC_NATSSUBSCRIPTION;
extern qore_classid_t CID_NATSSUBSCRIPTION;
extern QoreClass* QC_JETSTREAMCONTEXT;
extern qore_classid_t CID_JETSTREAMCONTEXT;
extern QoreClass* QC_NATSKEYVALUEWATCHER;
extern qore_classid_t CID_NATSKEYVALUEWATCHER;
extern QoreClass* QC_NATSKEYVALUESTORE;
extern qore_classid_t CID_NATSKEYVALUESTORE;
extern QoreClass* QC_NATSMICROSERVICE;
extern qore_classid_t CID_NATSMICROSERVICE;
extern QoreClass* QC_NATSMICROGROUP;
extern qore_classid_t CID_NATSMICROGROUP;

// Namespace
extern QoreNamespace NatsNs;

#endif // _QORE_NATS_MODULE_H
