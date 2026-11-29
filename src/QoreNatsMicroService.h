/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsMicroService.h QoreNatsMicroService class definition */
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

#ifndef _QORE_NATS_MICRO_SERVICE_H
#define _QORE_NATS_MICRO_SERVICE_H

#include "nats-module.h"
#include "NatsHelper.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

class QoreNatsMicroGroup;

//! Callback context for bridging nats.c micro request handlers to Qore closures
struct MicroEndpointCallbackContext {
    ResolvedCallReferenceNode* handler = nullptr;
    QoreProgram* pgm = nullptr;
    //! The sandbox of the code that added the endpoint
    /** cnats calls the handler on its own threads, which Qore did not start; each request is handled under this
        sandbox, so the handler can never do more than the code that registered it
    */
    QoreSandboxCapture sandbox;

    DLLLOCAL void cleanup(ExceptionSink* xsink) {
        if (handler) {
            handler->deref(xsink);
            handler = nullptr;
        }
        if (pgm) {
            pgm->deref(xsink);
            pgm = nullptr;
        }
    }
};

class NatsMicroServiceTracker;

//! The state of a microservice, shared by its object, its done handler and the tracker of its connection
/** A handler context can be used by a request handler on a cnats delivery thread until the last endpoint
    subscription of the service is complete, which cnats reports with the done handler; the contexts are released
    there, never while a request can still be handled.

    The module holds a reference to the cnats service (the one that microService_Destroy() releases) while \c svc or
    \c release_on_done is set; the members are guarded by \c m, except \c tracker, which is set when the service is
    created and never changes.
*/
struct MicroServiceState {
    std::mutex m;
    std::vector<MicroEndpointCallbackContext*> handlers;
    //! set by the done handler: the endpoints are complete, and a context registered later is released at once
    bool done = false;
    //! the service, while its object can use it; cleared when the module releases its reference
    microService* svc = nullptr;
    //! the service whose reference the done handler releases (see QoreNatsMicroService::releaseService())
    microService* release_on_done = nullptr;
    //! set when the connection of the service was closed or destroyed, which released the service
    bool conn_closed = false;
#ifdef DEBUG
    //! Debug-only: signalled when the done handler has set \c done
    std::condition_variable done_cond;
#endif
    //! the tracker of the connection, told when the done handler has run
    std::shared_ptr<NatsMicroServiceTracker> tracker;
};

//! The microservices created on a connection, which closing or destroying the connection releases (qore#7877)
/** cnats releases a service, and the module its handler contexts, only when the last endpoint subscription of the
    service is complete, which cnats reports on a delivery thread with the done handler.  The tracker counts the
    services of the connection whose done handler has not run, including those whose objects were destroyed while
    their endpoints drained and those that cnats refused after it subscribed their monitoring endpoints; closing the
    connection closes every subscription, so every such done handler runs, and the close waits for them (see
    QoreNatsConnection::close())
*/
class NatsMicroServiceTracker {
public:
    //! Locks the tracker for the creation of a service; see add()
    DLLLOCAL std::unique_lock<std::mutex> lock() {
        return std::unique_lock<std::mutex>(m);
    }

    //! Returns true if the connection is closed; the caller holds the lock
    DLLLOCAL bool isClosed() const {
        return closed;
    }

    //! Reserves room for a service, so that add() cannot fail; the caller holds the lock
    DLLLOCAL void reserve() {
        live.reserve(live.size() + 1);
    }

    //! Adds a service; the caller holds the lock and called reserve()
    /** @param done true if the done handler of the service has already run (cnats stopped it, for example because
        the connection was closed by the server, before the tracker was set in its state), in which case the close
        does not wait for it
    */
    DLLLOCAL void add(const std::shared_ptr<MicroServiceState>& state, bool done) {
        assert(live.size() < live.capacity());
        live.push_back(state);
        if (!done) {
            ++pending;
        }
    }

    //! Removes the service of an object that is destroyed, if the connection still has it
    DLLLOCAL void remove(const MicroServiceState* state);

    //! Called after the done handler of a service of the connection has run
    DLLLOCAL void serviceDone();

    //! Marks the connection closed, and returns its services that have an object
    DLLLOCAL std::vector<std::shared_ptr<MicroServiceState>> close();

#ifdef DEBUG
    //! Debug-only: sets the code that a close calls when it starts waiting for the done handlers; nullptr clears it
    DLLLOCAL static void setDebugWaitHook(ResolvedCallReferenceNode* code, ExceptionSink* xsink);
#endif

    //! Waits until the done handlers of all services of the connection have run
    /** Called after the connection is closed, which closes every subscription of the services, so that every done
        handler runs once the request handlers in progress have returned
    */
    DLLLOCAL void waitDone();

private:
    std::mutex m;
    //! signalled when the done handler of a service has run
    std::condition_variable cond;
    //! set when the connection is closed: no service can be created on it
    bool closed = false;
    //! the services of the connection that have an object and are not released
    std::vector<std::shared_ptr<MicroServiceState>> live;
    //! the number of services of the connection whose done handler has not run
    size_t pending = 0;
};

//! C++ wrapper for microService
class QoreNatsMicroService : public AbstractPrivateData {
public:
    //! Constructor
    /** @param tracker the tracker of the connection's services
    */
    DLLLOCAL QoreNatsMicroService(natsConnection* conn, const std::shared_ptr<NatsMicroServiceTracker>& tracker,
        const QoreHashNode* config, QoreProgram* pgm, ExceptionSink* xsink);

    //! Destructor
    DLLLOCAL virtual ~QoreNatsMicroService();

    //! Stop the microservice
    DLLLOCAL int stop(ExceptionSink* xsink);

    //! Check if the microservice is stopped
    DLLLOCAL bool isStopped() const;

    //! Get service information
    DLLLOCAL QoreHashNode* getInfo(ExceptionSink* xsink);

    //! Get service statistics
    DLLLOCAL QoreHashNode* getStats(ExceptionSink* xsink);

    //! Add a group to the service
    DLLLOCAL QoreNatsMicroGroup* addGroup(const char* prefix, ExceptionSink* xsink);

    //! Add an endpoint to the service
    DLLLOCAL int addEndpoint(const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink);

    //! Adds a sub-group to a group of the service
    DLLLOCAL QoreNatsMicroGroup* addSubGroup(microGroup* group, const char* prefix, ExceptionSink* xsink);

    //! Adds an endpoint to a group of the service
    DLLLOCAL int addGroupEndpoint(microGroup* group, const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink);

    //! Releases the module's reference to a service
    /** The service is released at once if its endpoints are complete; if the connection is open, the service stops
        by draining its endpoints, whose requests are still handled, and cnats frees it when the last one is
        complete; otherwise (the connection is closed or a drain cannot be started) the done handler releases the
        reference, as cnats completes the endpoints when the connection closes.  The service's object can no longer
        use it.

        @param conn_closed true if the connection of the service is closed, which released the service
    */
    DLLLOCAL static void releaseService(MicroServiceState& state, bool conn_closed);

#ifdef DEBUG
    //! Debug-only: makes the next service creation close its connection as cnats does, after the service is created
    /** The connection is closed and the done handler of the service has run before the service is set up, as when
        cnats closes the connection (for example because the server is gone) at that moment
    */
    DLLLOCAL static void setDebugCloseAfterCreate(bool enable);
#endif

    //! Returns true if the current thread runs a request handler of a microservice or releases its handlers
    /** Such a thread cannot wait for the done handlers of the services, one of which can wait for it
    */
    DLLLOCAL static bool inServiceCallback();

    //! Static request handler that bridges nats.c micro to Qore closures
    static microError* requestHandler(microRequest* req);

    //! Checks the name and the handler of an endpoint as cnats does, before cnats is given the endpoint
    /** cnats 3.12 refuses an endpoint with an invalid name or without a handler after it made the endpoint's subject,
        which it then does not release (micro.c: _new_endpoint()), so the module refuses such an endpoint itself
        (qore#7875); also an endpoint whose subject is that of an existing endpoint, which cnats would take as an
        update of that endpoint without checking its name or handler (one without a handler would then drop the
        endpoint's requests)

        @return 0 for OK, -1 if an exception was raised
    */
    DLLLOCAL static int checkEndpointConfig(const char* name, bool has_handler, ExceptionSink* xsink);

    //! Called by cnats when the last endpoint subscription of the service is complete
    /** Setting a done handler also makes cnats release the service when it is destroyed (cnats 3.12 releases the
        reference that the connection holds on the service only after calling the done handler)
    */
    static void serviceDone(microService* m);

    //! Releases handler contexts; can be called on a cnats thread
    static void releaseHandlers(std::vector<MicroEndpointCallbackContext*>& handlers);

private:
    //! Returns the service locked for use, or nullptr after raising an exception if it is no longer available
    DLLLOCAL microService* lockService(std::unique_lock<std::mutex>& lock, ExceptionSink* xsink) const;

    //! Adds an endpoint to the service or to one of its groups
    /** @param group the group, or nullptr for the service
    */
    DLLLOCAL int addEndpointIntern(microGroup* group, const QoreHashNode* config, QoreProgram* pgm,
        ExceptionSink* xsink);

    //! the process that created the object; see NatsCreatorProcess
    NatsCreatorProcess creator;
    //! the service, its handler contexts and the tracker of its connection
    std::shared_ptr<MicroServiceState> state;

    // non-copyable
    QoreNatsMicroService(const QoreNatsMicroService&) = delete;
    QoreNatsMicroService& operator=(const QoreNatsMicroService&) = delete;
};

#endif // _QORE_NATS_MICRO_SERVICE_H
