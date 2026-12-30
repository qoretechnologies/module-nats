/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsMicroService.cpp QoreNatsMicroService implementation */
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

#include "QoreNatsMicroService.h"
#include "QoreNatsMicroGroup.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>

namespace {
//! The states of the microservices whose done handler cnats can call, by the id given to cnats as the state
/** cnats calls a service's done handler when the last endpoint subscription of the service is complete, on a
    delivery thread; after micro_AddService() fails, it calls it only if the service had added an endpoint before the
    failure, which its caller cannot tell (qore#7875).  The done handler therefore finds the state by an id, not by a
    pointer that it owns: a service that failed to be created removes its id at once, and a done handler that runs for
    it later finds nothing to release.  Never destroyed, as a done handler can run on a cnats thread while the process
    exits.  A child process created with fork() uses a registry of its own and abandons the parent's (its memory is
    released with the process): the parent's services are abandoned in the child (see NatsCreatorProcess), and the
    parent's registry can have been locked by a thread of the parent, which does not run in the child, when fork()
    was called.
*/
class MicroServiceStates {
public:
    static MicroServiceStates& get() {
        static std::atomic<MicroServiceStates*> states{nullptr};
        MicroServiceStates* current = states.load(std::memory_order_acquire);
        while (!current || current->creator.isForkedChild()) {
            // the first registry of this process; one of a parent process is abandoned, never locked
            MicroServiceStates* created = new MicroServiceStates;
            if (states.compare_exchange_strong(current, created, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return *created;
            }
            // another thread made the registry first: it is used
            delete created;
        }
        return *current;
    }

    //! Registers a state; returns its id, never 0
    uintptr_t add(const std::shared_ptr<MicroServiceState>& state) {
        std::lock_guard<std::mutex> lock(m);
        uintptr_t id = ++last_id;
        map.emplace(id, state);
        return id;
    }

    //! Removes a state, if it is registered
    void remove(uintptr_t id) {
        std::lock_guard<std::mutex> lock(m);
        map.erase(id);
    }

    //! Removes and returns a state, or an empty pointer if it is not registered
    std::shared_ptr<MicroServiceState> take(uintptr_t id) {
        std::lock_guard<std::mutex> lock(m);
        auto i = map.find(id);
        if (i == map.end()) {
            return std::shared_ptr<MicroServiceState>();
        }
        std::shared_ptr<MicroServiceState> rv = std::move(i->second);
        map.erase(i);
        return rv;
    }

private:
    //! the process that the registry belongs to
    NatsCreatorProcess creator;
    std::mutex m;
    std::unordered_map<uintptr_t, std::shared_ptr<MicroServiceState>> map;
    uintptr_t last_id = 0;
};

//! The registration of a microservice's state, removed unless the service is created
class MicroServiceStateRegistration {
public:
    explicit MicroServiceStateRegistration(const std::shared_ptr<MicroServiceState>& state)
            : id(MicroServiceStates::get().add(state)) {
    }

    ~MicroServiceStateRegistration() {
        if (!kept) {
            MicroServiceStates::get().remove(id);
        }
    }

    MicroServiceStateRegistration(const MicroServiceStateRegistration&) = delete;
    MicroServiceStateRegistration& operator=(const MicroServiceStateRegistration&) = delete;

    //! The service is created: its done handler takes the state
    void keep() {
        kept = true;
    }

    //! The state that cnats gives the done handler
    void* token() const {
        return reinterpret_cast<void*>(id);
    }

private:
    uintptr_t id;
    bool kept = false;
};

//! The error text of a service that was released when its connection was closed
constexpr const char* released_error = "the microservice was released when its connection was closed";

#ifdef DEBUG
//! Debug-only: see QoreNatsMicroService::setDebugCloseAfterCreate()
std::atomic<bool> debug_close_after_create{false};

//! Debug-only: the code that a close calls when it starts waiting; see NatsMicroServiceTracker::setDebugWaitHook()
std::mutex debug_wait_hook_lock;
ResolvedCallReferenceNode* debug_wait_hook = nullptr;
#endif

//! The number of service callbacks that the current thread runs; see QoreNatsMicroService::inServiceCallback()
thread_local int service_callback_depth = 0;

//! Marks the current thread as running a service callback while it exists
class ServiceCallbackScope {
public:
    ServiceCallbackScope() {
        ++service_callback_depth;
    }

    ~ServiceCallbackScope() {
        --service_callback_depth;
    }

    ServiceCallbackScope(const ServiceCallbackScope&) = delete;
    ServiceCallbackScope& operator=(const ServiceCallbackScope&) = delete;
};
}

microError* QoreNatsMicroService::requestHandler(microRequest* req) {
    MicroEndpointCallbackContext* ctx =
        static_cast<MicroEndpointCallbackContext*>(microRequest_GetEndpointState(req));
    if (!ctx || !ctx->handler || !ctx->pgm) {
        return micro_Errorf("no handler configured");
    }

    // the handler cannot wait for the done handler of its own service, which runs when it returns
    ServiceCallbackScope scope;
    NatsThreadRegistration reg;
    if (!reg) {
        // the process ends (exit() has begun) or no thread number is free: the handler cannot run
        return micro_Errorf("the request cannot be handled now");
    }
    // the request is handled, and anything the handler leaves behind is released, under the sandbox of the code
    // that added the endpoint
    QoreSandboxCaptureHelper sch(ctx->sandbox);
    ExceptionSink xsink;
    QoreExternalProgramContextHelper pch(&xsink, ctx->pgm);
    if (xsink) {
        xsink.clear();
        return micro_Errorf("failed to acquire program context");
    }

    // Build request hash
    ReferenceHolder<QoreHashNode> req_hash(new QoreHashNode(autoTypeInfo), &xsink);
    const char* subject = microRequest_GetSubject(req);
    if (subject) {
        req_hash->setKeyValue("subject", new QoreStringNode(subject), &xsink);
        if (xsink) {
            xsink.clear();
            return micro_Errorf("failed to build request hash");
        }
    }
    const char* data = microRequest_GetData(req);
    int data_len = microRequest_GetDataLength(req);
    if (data && data_len > 0) {
        SimpleRefHolder<BinaryNode> bin(new BinaryNode());
        bin->append(data, data_len);
        req_hash->setKeyValue("data", bin.release(), &xsink);
        if (xsink) {
            xsink.clear();
            return micro_Errorf("failed to build request hash");
        }
    }

    // Call the Qore handler
    ReferenceHolder<QoreListNode> args(new QoreListNode(autoTypeInfo), &xsink);
    args->push(req_hash.release(), &xsink);
    if (xsink) {
        xsink.clear();
        return micro_Errorf("failed to build handler arguments");
    }
    ValueHolder rv(ctx->handler->execValue(*args, &xsink), &xsink);

    if (xsink) {
        QoreString err_msg("handler error");
        const QoreValue desc = xsink.getExceptionDesc();
        if (desc.getType() == NT_STRING) {
            QoreStringValueHelper desc_str(desc);
            err_msg.clear();
            err_msg.concat(desc_str->c_str());
        }
        xsink.clear();
        return micro_Errorf("%s", err_msg.c_str());
    }

    // Send response based on return value type
    if (rv->getType() == NT_STRING) {
        QoreStringValueHelper str(*rv);
        return microRequest_Respond(req, str->c_str(), str->size());
    } else if (rv->getType() == NT_BINARY) {
        const BinaryNode* bin = rv->get<const BinaryNode>();
        return microRequest_Respond(req, static_cast<const char*>(bin->getPtr()),
            bin->size());
    } else if (rv->getType() == NT_NOTHING || rv->getType() == NT_NULL) {
        // Respond with empty data
        return microRequest_Respond(req, "", 0);
    }

    // Default: respond with empty data
    return microRequest_Respond(req, "", 0);
}

QoreNatsMicroService::QoreNatsMicroService(natsConnection* conn,
        const std::shared_ptr<NatsMicroServiceTracker>& tracker, const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink) {
    // Extract config fields
    QoreValue v_name = config->getKeyValue("name");
    QoreValue v_version = config->getKeyValue("version");
    QoreValue v_description = config->getKeyValue("description");
    QoreValue v_endpoint = config->getKeyValue("endpoint");

    if (v_name.getType() != NT_STRING || v_version.getType() != NT_STRING) {
        xsink->raiseException("NATS-MICRO-ERROR",
            "microservice config requires 'name' and 'version' fields");
        return;
    }

    // the default endpoint is checked before the service is created
    const QoreHashNode* ep_hash = nullptr;
    if (v_endpoint.getType() == NT_HASH) {
        ep_hash = v_endpoint.get<const QoreHashNode>();
        QoreValue ep_name = ep_hash->getKeyValue("name");
        QoreValue ep_handler = ep_hash->getKeyValue("handler");
        if (ep_name.getType() != NT_STRING) {
            xsink->raiseException("NATS-MICRO-ERROR",
                "endpoint config requires 'name' field");
            return;
        }
        QoreStringValueHelper ep_name_str(ep_name);
        if (checkEndpointConfig(ep_name_str->c_str(),
                ep_handler.getType() != NT_NOTHING && ep_handler.getType() != NT_NULL, xsink)) {
            return;
        }
    }

    // Build the microServiceConfig
    microServiceConfig svc_cfg = {};
    QoreStringValueHelper name_str(v_name);
    QoreStringValueHelper version_str(v_version);
    svc_cfg.Name = name_str->c_str();
    svc_cfg.Version = version_str->c_str();
    QoreStringValueHelper desc_str(v_description);
    if (v_description.getType() == NT_STRING) {
        svc_cfg.Description = desc_str->c_str();
    }

    // the done handler releases the handler contexts and makes cnats release the service; it finds the state shared
    // with it by the id that the service's state pointer holds
    state = std::make_shared<MicroServiceState>();
    MicroServiceStateRegistration state_reg(state);
    svc_cfg.State = state_reg.token();
    svc_cfg.DoneHandler = serviceDone;

    {
        // a service is created on the connection either before it is closed, and then released by the close, or not
        // at all
        std::unique_lock<std::mutex> tl = tracker->lock();
        if (tracker->isClosed()) {
            xsink->raiseException("NATS-MICRO-ERROR", "failed to create microservice '%s': the connection is closed",
                svc_cfg.Name);
            return;
        }
        // nothing can fail once the service exists
        tracker->reserve();

        // the default endpoint is added once the service exists: cnats refuses an endpoint (for example one with an
        // invalid subject) after it subscribed the monitoring endpoints of the service, and then drains them, and
        // the module has to know when they are complete (qore#7877)
        microService* svc = nullptr;
        microError* err = micro_AddService(&svc, conn, &svc_cfg);
        if (err) {
            // no endpoint of the service is subscribed unless cnats ran out of resources, or the connection was closed
            // by the server, while it subscribed the monitoring endpoints; a done handler called for them finds no
            // state, as the registration of the state is removed when this constructor returns
            nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
                "failed to create microservice '%s'", svc_cfg.Name);
            return;
        }

        // the service is created: its done handler takes the state, and the connection waits for it when it closes
        state_reg.keep();
#ifdef DEBUG
        if (debug_close_after_create.exchange(false)) {
            // the connection is closed as cnats closes it, and the done handler runs, before the service is set up
            natsConnection_Close(conn);
            std::unique_lock<std::mutex> sl(state->m);
            state->done_cond.wait(sl, [this] { return state->done; });
        }
#endif
        bool done;
        {
            // the done handler can run as soon as the service exists, if cnats stops it by closing the connection;
            // when it ran before the tracker is set here, it did not tell the tracker, which then must not wait for
            // it (qore#7877)
            std::lock_guard<std::mutex> sl(state->m);
            state->svc = svc;
            state->tracker = tracker;
            done = state->done;
        }
        tracker->add(state, done);
    }

    if (ep_hash && addEndpointIntern(nullptr, ep_hash, pgm, xsink)) {
        // the service is refused: its monitoring endpoints drain, and the done handler of the service runs when they
        // are complete
        tracker->remove(state.get());
        releaseService(*state, false);
        return;
    }
}

int QoreNatsMicroService::checkEndpointConfig(const char* name, bool has_handler, ExceptionSink* xsink) {
    // the rule of cnats (micro_is_valid_name()): a name of at least one letter, digit, '_' or '-'; ASCII letters and
    // digits only, which cnats takes as such in every locale (it tests with isalnum())
    bool valid = *name;
    for (const char* p = name; *p; ++p) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            valid = false;
            break;
        }
    }
    if (!valid) {
        xsink->raiseException("NATS-MICRO-ERROR", "invalid endpoint name '%s': a name consists of letters, digits, "
            "'_' and '-'", name);
        return -1;
    }
    if (!has_handler) {
        xsink->raiseException("NATS-MICRO-ERROR", "endpoint '%s' requires a 'handler'", name);
        return -1;
    }
    return 0;
}

void QoreNatsMicroService::serviceDone(microService* m) {
    std::shared_ptr<MicroServiceState> done_state =
        MicroServiceStates::get().take(reinterpret_cast<uintptr_t>(microService_GetState(m)));
    // a service that failed to be created has no state
    if (!done_state) {
        return;
    }
    std::vector<MicroEndpointCallbackContext*> handlers;
    microService* release = nullptr;
    std::shared_ptr<NatsMicroServiceTracker> tracker;
    {
        std::lock_guard<std::mutex> lock(done_state->m);
        done_state->done = true;
#ifdef DEBUG
        done_state->done_cond.notify_all();
#endif
        handlers.swap(done_state->handlers);
        release = done_state->release_on_done;
        done_state->release_on_done = nullptr;
        tracker = done_state->tracker;
    }
    if (release) {
        assert(release == m);
        // the service is stopped and has no endpoints: this only releases the module's reference, and cnats frees
        // the service when it releases its own after this handler returns
        microError_Ignore(microService_Destroy(release));
    }
    releaseHandlers(handlers);
    // the handlers are released (or, on a thread of the C client that Qore refused to register, queued for a Qore
    // thread; see releaseHandlers()): a close of the connection that waits for the service can return
    if (tracker) {
        tracker->serviceDone();
    }
}

void QoreNatsMicroService::releaseHandlers(std::vector<MicroEndpointCallbackContext*>& handlers) {
    if (handlers.empty()) {
        return;
    }
    // the done handler runs on a cnats thread or a Qore thread; code that a handler's release runs cannot wait for
    // the done handlers of services (see inServiceCallback())
    ServiceCallbackScope scope;
    NatsThreadRegistration reg;
    if (!reg) {
        // the process ends (exit() has begun) or no thread number is free: the handlers are released by a Qore
        // thread later; if the list cannot be allocated, they are left as they are
        auto* rest = new (std::nothrow) std::vector<MicroEndpointCallbackContext*>;
        if (rest) {
            rest->swap(handlers);
            nats_defer_release([] (void* arg) {
                std::unique_ptr<std::vector<MicroEndpointCallbackContext*>> v(
                    static_cast<std::vector<MicroEndpointCallbackContext*>*>(arg));
                releaseHandlers(*v);
            }, rest);
        }
        handlers.clear();
        return;
    }
    ExceptionSink xsink;
    for (MicroEndpointCallbackContext* ctx : handlers) {
        {
            // the handler is released, in the context of its Program, under the sandbox of the code that added
            // the endpoint, like the requests it handled; so is an exception that its release raises
            QoreSandboxCaptureHelper sch(ctx->sandbox);
            if (ctx->pgm) {
                QoreExternalProgramContextHelper pch(&xsink, ctx->pgm);
                if (ctx->handler) {
                    ctx->handler->deref(&xsink);
                    ctx->handler = nullptr;
                }
            }
            ctx->cleanup(&xsink);
            // an exception raised by the destructor of a handler's state cannot be reported to a caller
            xsink.clear();
        }
        delete ctx;
    }
    handlers.clear();
}

bool QoreNatsMicroService::inServiceCallback() {
    return service_callback_depth > 0;
}

void QoreNatsMicroService::releaseService(MicroServiceState& st, bool conn_closed) {
    microService* release;
    {
        std::lock_guard<std::mutex> lock(st.m);
        release = st.svc;
        if (!release) {
            return;
        }
        st.svc = nullptr;
        if (conn_closed) {
            st.conn_closed = true;
        }
        if (!st.done) {
            if (!conn_closed) {
                // the service stops by draining its endpoints, whose requests are still handled; when the last
                // endpoint is complete, the done handler releases the handler contexts, and cnats frees the service
                microError* err = microService_Destroy(release);
                if (!err) {
                    return;
                }
                // cnats marks the service stopped, then drains its endpoints; when a drain cannot be started, which
                // is the case when the connection is closed or draining, it reports the error without releasing the
                // reference (cnats 3.12, micro.c: _stop_service()), and the endpoints that are not drained complete
                // when the connection closes
                microError_Destroy(err);
            }
            // the connection is closed, so the endpoints are complete when their delivery threads have handled the
            // close; the done handler, which runs then, releases the reference, which cnats can only do when the
            // service has no endpoints: releasing it before would drain them again on a closed connection
            st.release_on_done = release;
            return;
        }
    }
    // the endpoints are complete: the service is stopped and has no endpoints, so this releases the reference, and
    // cnats frees the service if it has released its own
    microError_Ignore(microService_Destroy(release));
}

microService* QoreNatsMicroService::lockService(std::unique_lock<std::mutex>& lock, ExceptionSink* xsink) const {
    lock = std::unique_lock<std::mutex>(state->m);
    if (!state->svc) {
        if (state->conn_closed) {
            xsink->raiseException("NATS-MICRO-ERROR", "%s", released_error);
        } else {
            xsink->raiseException("NATS-MICRO-ERROR", "microservice has been destroyed");
        }
        lock.unlock();
        return nullptr;
    }
    return state->svc;
}

QoreNatsMicroService::~QoreNatsMicroService() {
    if (creator.isForkedChild()) {
        // the service and its endpoints belong to the parent: stopping it would wait for the completion of its
        // endpoints, which the C client's threads in the parent report (see NatsCreatorProcess)
        return;
    }
    if (!state) {
        return;
    }
    {
        std::shared_ptr<NatsMicroServiceTracker> tracker;
        {
            std::lock_guard<std::mutex> lock(state->m);
            tracker = state->tracker;
        }
        if (tracker) {
            tracker->remove(state.get());
        }
    }
    // the service stops by draining its endpoints, whose requests are still handled; the connection waits for their
    // completion when it is closed
    releaseService(*state, false);
}

int QoreNatsMicroService::stop(ExceptionSink* xsink) {
    std::unique_lock<std::mutex> lock;
    microService* svc = lockService(lock, xsink);
    if (!svc) {
        return -1;
    }
    microError* err = microService_Stop(svc);
    if (err) {
        nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
            "failed to stop microservice");
        return -1;
    }
    return 0;
}

bool QoreNatsMicroService::isStopped() const {
    std::lock_guard<std::mutex> lock(state->m);
    if (!state->svc) {
        return true;
    }
    return microService_IsStopped(state->svc);
}

QoreHashNode* QoreNatsMicroService::getInfo(ExceptionSink* xsink) {
    std::unique_lock<std::mutex> lock;
    microService* svc = lockService(lock, xsink);
    if (!svc) {
        return nullptr;
    }

    microServiceInfo* info = nullptr;
    microError* err = microService_GetInfo(&info, svc);
    if (err) {
        nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
            "failed to get microservice info");
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsMicroServiceInfo, xsink),
        xsink);
    if (*xsink) {
        microServiceInfo_Destroy(info);
        return nullptr;
    }

    if (info->Name) {
        h->setKeyValue("name", new QoreStringNode(info->Name), xsink);
        if (*xsink) {
            microServiceInfo_Destroy(info);
            return nullptr;
        }
    }
    if (info->Version) {
        h->setKeyValue("version", new QoreStringNode(info->Version), xsink);
        if (*xsink) {
            microServiceInfo_Destroy(info);
            return nullptr;
        }
    }
    if (info->Description) {
        h->setKeyValue("description", new QoreStringNode(info->Description), xsink);
        if (*xsink) {
            microServiceInfo_Destroy(info);
            return nullptr;
        }
    }
    if (info->Id) {
        h->setKeyValue("id", new QoreStringNode(info->Id), xsink);
        if (*xsink) {
            microServiceInfo_Destroy(info);
            return nullptr;
        }
    }

    // Build endpoints list
    if (info->Endpoints && info->EndpointsLen > 0) {
        ReferenceHolder<QoreListNode> ep_list(new QoreListNode(
            hashdeclNatsMicroEndpointInfo->getTypeInfo()), xsink);
        for (int i = 0; i < info->EndpointsLen; ++i) {
            ReferenceHolder<QoreHashNode> ep(
                new QoreHashNode(hashdeclNatsMicroEndpointInfo, xsink), xsink);
            if (*xsink) {
                microServiceInfo_Destroy(info);
                return nullptr;
            }
            if (info->Endpoints[i].Name) {
                ep->setKeyValue("name", new QoreStringNode(info->Endpoints[i].Name), xsink);
                if (*xsink) {
                    microServiceInfo_Destroy(info);
                    return nullptr;
                }
            }
            if (info->Endpoints[i].Subject) {
                ep->setKeyValue("subject", new QoreStringNode(info->Endpoints[i].Subject),
                    xsink);
                if (*xsink) {
                    microServiceInfo_Destroy(info);
                    return nullptr;
                }
            }
            ep_list->push(ep.release(), xsink);
            if (*xsink) {
                microServiceInfo_Destroy(info);
                return nullptr;
            }
        }
        h->setKeyValue("endpoints", ep_list.release(), xsink);
        if (*xsink) {
            microServiceInfo_Destroy(info);
            return nullptr;
        }
    }

    microServiceInfo_Destroy(info);
    return h.release();
}

QoreHashNode* QoreNatsMicroService::getStats(ExceptionSink* xsink) {
    std::unique_lock<std::mutex> lock;
    microService* svc = lockService(lock, xsink);
    if (!svc) {
        return nullptr;
    }

    microServiceStats* stats = nullptr;
    microError* err = microService_GetStats(&stats, svc);
    if (err) {
        nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
            "failed to get microservice stats");
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsMicroServiceStats, xsink),
        xsink);
    if (*xsink) {
        microServiceStats_Destroy(stats);
        return nullptr;
    }

    if (stats->Name) {
        h->setKeyValue("name", new QoreStringNode(stats->Name), xsink);
        if (*xsink) {
            microServiceStats_Destroy(stats);
            return nullptr;
        }
    }
    if (stats->Version) {
        h->setKeyValue("version", new QoreStringNode(stats->Version), xsink);
        if (*xsink) {
            microServiceStats_Destroy(stats);
            return nullptr;
        }
    }
    if (stats->Id) {
        h->setKeyValue("id", new QoreStringNode(stats->Id), xsink);
        if (*xsink) {
            microServiceStats_Destroy(stats);
            return nullptr;
        }
    }

    // Started timestamp - int64_t nanoseconds since epoch
    if (stats->Started > 0) {
        int64 started_us = stats->Started / 1000;
        h->setKeyValue("started", DateTimeNode::makeAbsolute(
            currentTZ(), started_us / 1000000, (int)(started_us % 1000000)), xsink);
        if (*xsink) {
            microServiceStats_Destroy(stats);
            return nullptr;
        }
    }

    // Build endpoints list
    if (stats->Endpoints && stats->EndpointsLen > 0) {
        ReferenceHolder<QoreListNode> ep_list(new QoreListNode(
            hashdeclNatsMicroEndpointStats->getTypeInfo()), xsink);
        for (int i = 0; i < stats->EndpointsLen; ++i) {
            ReferenceHolder<QoreHashNode> ep(
                new QoreHashNode(hashdeclNatsMicroEndpointStats, xsink), xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
            if (stats->Endpoints[i].Name) {
                ep->setKeyValue("name", new QoreStringNode(stats->Endpoints[i].Name), xsink);
                if (*xsink) {
                    microServiceStats_Destroy(stats);
                    return nullptr;
                }
            }
            if (stats->Endpoints[i].Subject) {
                ep->setKeyValue("subject",
                    new QoreStringNode(stats->Endpoints[i].Subject), xsink);
                if (*xsink) {
                    microServiceStats_Destroy(stats);
                    return nullptr;
                }
            }
            ep->setKeyValue("num_requests",
                (int64)stats->Endpoints[i].NumRequests, xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
            ep->setKeyValue("num_errors",
                (int64)stats->Endpoints[i].NumErrors, xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
            // Combine seconds and nanoseconds into total nanoseconds
            int64 total_ns = stats->Endpoints[i].ProcessingTimeSeconds * 1000000000LL
                + stats->Endpoints[i].ProcessingTimeNanoseconds;
            ep->setKeyValue("processing_time_ns", total_ns, xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
            ep->setKeyValue("average_processing_time_ns",
                (int64)stats->Endpoints[i].AverageProcessingTimeNanoseconds, xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
            if (stats->Endpoints[i].LastErrorString[0] != '\0') {
                ep->setKeyValue("last_error",
                    new QoreStringNode(stats->Endpoints[i].LastErrorString), xsink);
                if (*xsink) {
                    microServiceStats_Destroy(stats);
                    return nullptr;
                }
            }
            ep_list->push(ep.release(), xsink);
            if (*xsink) {
                microServiceStats_Destroy(stats);
                return nullptr;
            }
        }
        h->setKeyValue("endpoints", ep_list.release(), xsink);
        if (*xsink) {
            microServiceStats_Destroy(stats);
            return nullptr;
        }
    }

    microServiceStats_Destroy(stats);
    return h.release();
}

QoreNatsMicroGroup* QoreNatsMicroService::addGroup(const char* prefix,
        ExceptionSink* xsink) {
    return addSubGroup(nullptr, prefix, xsink);
}

QoreNatsMicroGroup* QoreNatsMicroService::addSubGroup(microGroup* group, const char* prefix, ExceptionSink* xsink) {
    std::unique_lock<std::mutex> lock;
    microService* svc = lockService(lock, xsink);
    if (!svc) {
        return nullptr;
    }

    microGroupConfig grp_cfg = {};
    grp_cfg.Prefix = prefix;

    // a group belongs to the service, which frees it: it is used only while the service is available
    microGroup* grp = nullptr;
    microError* err = group
        ? microGroup_AddGroup(&grp, group, &grp_cfg)
        : microService_AddGroup(&grp, svc, &grp_cfg);
    if (err) {
        if (group) {
            nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
                "failed to add sub-group '%s'", prefix);
        } else {
            nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
                "failed to add group '%s'", prefix);
        }
        return nullptr;
    }

    return new QoreNatsMicroGroup(grp, this);
}

int QoreNatsMicroService::addEndpoint(const QoreHashNode* config,
        QoreProgram* pgm, ExceptionSink* xsink) {
    return addEndpointIntern(nullptr, config, pgm, xsink);
}

int QoreNatsMicroService::addGroupEndpoint(microGroup* group, const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink) {
    return addEndpointIntern(group, config, pgm, xsink);
}

int QoreNatsMicroService::addEndpointIntern(microGroup* group, const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink) {
    QoreValue ep_name = config->getKeyValue("name");
    QoreValue ep_subject = config->getKeyValue("subject");
    QoreValue ep_handler = config->getKeyValue("handler");

    if (ep_name.getType() != NT_STRING) {
        xsink->raiseException("NATS-MICRO-ERROR",
            "endpoint config requires 'name' field");
        return -1;
    }

    microEndpointConfig ep_cfg = {};
    QoreStringValueHelper ep_name_str(ep_name);
    if (checkEndpointConfig(ep_name_str->c_str(),
            ep_handler.getType() != NT_NOTHING && ep_handler.getType() != NT_NULL, xsink)) {
        return -1;
    }
    ep_cfg.Name = ep_name_str->c_str();
    QoreStringValueHelper ep_subject_str(ep_subject);
    if (ep_subject.getType() == NT_STRING) {
        ep_cfg.Subject = ep_subject_str->c_str();
    }

    // checkEndpointConfig() ensures that the endpoint has a handler
    const ResolvedCallReferenceNode* handler = ep_handler.get<const ResolvedCallReferenceNode>();
    std::unique_ptr<MicroEndpointCallbackContext> ctx(new MicroEndpointCallbackContext());
    ctx->handler = handler->refRefSelf();
    ctx->pgm = pgm;
    ctx->pgm->ref();
    ep_cfg.Handler = requestHandler;
    ep_cfg.State = ctx.get();

    {
        // an endpoint is added either before the connection is closed, so that the close completes it, or not at all:
        // cnats does not complete an endpoint whose subscription the close closes before cnats set its completion
        // handler (cnats 3.12, micro_endpoint.c: micro_start_endpoint()), and the done handler of its service would
        // then never run; the tracker is set when the service is created and never changes
        assert(state->tracker);
        std::unique_lock<std::mutex> tl = state->tracker->lock();
        std::unique_lock<std::mutex> lock;
        microService* svc = lockService(lock, xsink);
        if (svc && state->tracker->isClosed()) {
            // the connection is being closed, which releases the service
            xsink->raiseException("NATS-MICRO-ERROR", "%s", released_error);
            svc = nullptr;
        }
        if (svc) {
            state->handlers.reserve(state->handlers.size() + 1);
            microError* err = group
                ? microGroup_AddEndpoint(group, &ep_cfg)
                : microService_AddEndpoint(svc, &ep_cfg);
            if (!err) {
                // the endpoint can handle requests until the done handler of the service releases its context (room
                // for it was reserved before the endpoint was added, so this cannot fail); the
                // service is not stopped, as cnats adds no endpoint to a stopped one, so its done handler has not run
                assert(!state->done);
                if (!state->done) {
                    state->handlers.push_back(ctx.release());
                    return 0;
                }
                // the release runs Qore code, which can use the service or close its connection
                lock.unlock();
                tl.unlock();
                std::vector<MicroEndpointCallbackContext*> handlers = {ctx.release()};
                releaseHandlers(handlers);
                return 0;
            }
            if (group) {
                nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
                    "failed to add endpoint '%s' to group", ep_cfg.Name);
            } else {
                nats_micro_error(xsink, "NATS-MICRO-ERROR", err,
                    "failed to add endpoint '%s'", ep_cfg.Name);
            }
        }
    }
    // the endpoint was not added, so its context is not used
    ctx->cleanup(xsink);
    return -1;
}

void NatsMicroServiceTracker::remove(const MicroServiceState* state) {
    std::lock_guard<std::mutex> lock(m);
    for (auto i = live.begin(), e = live.end(); i != e; ++i) {
        if (i->get() == state) {
            live.erase(i);
            return;
        }
    }
}

void NatsMicroServiceTracker::serviceDone() {
    std::lock_guard<std::mutex> lock(m);
    assert(pending > 0);
    if (!--pending) {
        cond.notify_all();
    }
}

std::vector<std::shared_ptr<MicroServiceState>> NatsMicroServiceTracker::close() {
    std::vector<std::shared_ptr<MicroServiceState>> rv;
    std::lock_guard<std::mutex> lock(m);
    closed = true;
    rv.swap(live);
    return rv;
}

#ifdef DEBUG
void NatsMicroServiceTracker::setDebugWaitHook(ResolvedCallReferenceNode* code, ExceptionSink* xsink) {
    ResolvedCallReferenceNode* old;
    {
        std::lock_guard<std::mutex> lock(debug_wait_hook_lock);
        old = debug_wait_hook;
        debug_wait_hook = code;
    }
    if (old) {
        old->deref(xsink);
    }
}

void QoreNatsMicroService::setDebugCloseAfterCreate(bool enable) {
    debug_close_after_create.store(enable);
}
#endif

void NatsMicroServiceTracker::waitDone() {
#ifdef DEBUG
    ResolvedCallReferenceNode* hook = nullptr;
    {
        std::lock_guard<std::mutex> lock(debug_wait_hook_lock);
        if (debug_wait_hook) {
            hook = debug_wait_hook->refRefSelf();
        }
    }
    if (hook) {
        bool waiting;
        {
            std::lock_guard<std::mutex> lock(m);
            waiting = pending > 0;
        }
        // the hook is told whether the close is about to wait for done handlers
        ExceptionSink xsink;
        {
            ReferenceHolder<QoreListNode> args(new QoreListNode(autoTypeInfo), &xsink);
            args->push(waiting, &xsink);
            hook->execValue(*args, &xsink).discard(&xsink);
        }
        hook->deref(&xsink);
        // a debug hook's exception cannot be reported to the closing code
        xsink.clear();
    }
#endif
    std::unique_lock<std::mutex> lock(m);
    cond.wait(lock, [this] { return !pending; });
}
