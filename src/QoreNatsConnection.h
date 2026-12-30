/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsConnection.h QoreNatsConnection class definition */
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

#ifndef _QORE_NATS_CONNECTION_H
#define _QORE_NATS_CONNECTION_H

#include "nats-module.h"
#include "NatsHelper.h"
#include "QoreNatsMicroService.h"

#include <atomic>
#include <map>
#include <memory>
#include <string>

//! Callback context for bridging nats.c callbacks to Qore closures
/** cnats calls the callbacks on its asynchronous callback thread, which can still run a callback that was posted
    before the connection was destroyed: the context is reference counted, with one reference for the connection
    object and one for the closed callback, which is always registered and is the last callback that cnats posts for
    a connection; the last reference releases the closures and deletes the context
*/
struct NatsCallbackContext {
    ResolvedCallReferenceNode* on_disconnect = nullptr;
    ResolvedCallReferenceNode* on_reconnect = nullptr;
    ResolvedCallReferenceNode* on_closed = nullptr;
    ResolvedCallReferenceNode* on_error = nullptr;
    ResolvedCallReferenceNode* on_lame_duck = nullptr;
    ResolvedCallReferenceNode* on_discovered_servers = nullptr;
    QoreProgram* pgm = nullptr;
    //! The sandbox of the code that created the connection and registered the callbacks
    /** cnats calls the callbacks on its own threads, which Qore did not start; each callback runs under this
        sandbox, so it can never do more than the code that registered it
    */
    QoreSandboxCapture sandbox;
    //! the references to the context; see the class description
    std::atomic<int> refs{1};

    //! Adds a reference to the context
    DLLLOCAL void ref() {
        refs.fetch_add(1);
    }

    //! Removes a reference; the last one releases the closures and deletes the context, on any thread
    /** On a thread of the C client that Qore refuses to register (see NatsThreadRegistration), the last reference is
        released later on a Qore thread (nats_defer_release())
    */
    DLLLOCAL void release();

    //! Releases the closures and deletes the context; on a Qore thread
    DLLLOCAL void destroy();

    DLLLOCAL void cleanup(ExceptionSink* xsink) {
        if (on_disconnect) { on_disconnect->deref(xsink); on_disconnect = nullptr; }
        if (on_reconnect) { on_reconnect->deref(xsink); on_reconnect = nullptr; }
        if (on_closed) { on_closed->deref(xsink); on_closed = nullptr; }
        if (on_error) { on_error->deref(xsink); on_error = nullptr; }
        if (on_lame_duck) { on_lame_duck->deref(xsink); on_lame_duck = nullptr; }
        if (on_discovered_servers) { on_discovered_servers->deref(xsink); on_discovered_servers = nullptr; }
        if (pgm) { pgm->deref(xsink); pgm = nullptr; }
    }
};

//! C++ wrapper for natsConnection + natsOptions
class QoreNatsConnection : public AbstractPrivateData {
public:
    //! Constructor with URL string
    DLLLOCAL QoreNatsConnection(const char* url, ExceptionSink* xsink);

    //! Constructor with options hash
    DLLLOCAL QoreNatsConnection(const QoreHashNode* opts, QoreProgram* pgm,
        ExceptionSink* xsink);

    //! Destructor
    DLLLOCAL virtual ~QoreNatsConnection();

    //! Publish a message
    DLLLOCAL int publish(const char* subject, const void* data, int data_len,
        ExceptionSink* xsink);

    //! Publish a message with headers
    DLLLOCAL int publishMsg(const char* subject, const void* data, int data_len,
        const QoreHashNode* headers, ExceptionSink* xsink);

    //! Request/reply
    DLLLOCAL QoreHashNode* request(const char* subject, const void* data, int data_len,
        int64 timeout_ms, ExceptionSink* xsink);

    //! Subscribe to a subject
    DLLLOCAL QoreNatsSubscription* subscribe(const char* subject, ExceptionSink* xsink);

    //! Queue subscribe to a subject
    DLLLOCAL QoreNatsSubscription* queueSubscribe(const char* subject, const char* queue,
        ExceptionSink* xsink);

    //! Create a JetStream context
    DLLLOCAL QoreNatsJetStream* jetStream(ExceptionSink* xsink);

    //! Drain the connection
    DLLLOCAL int drain(ExceptionSink* xsink);

    //! Close the connection
    /** Releases the microservices created on the connection; waits until their request handlers in progress have
        returned and their handlers are released, unless called by a request handler of a microservice or by the
        release of its handlers (see NatsMicroServiceTracker)
    */
    DLLLOCAL void close();

    //! Flush pending data
    DLLLOCAL int flush(int64 timeout_ms, ExceptionSink* xsink);

    //! Check if connected
    DLLLOCAL bool isConnected() const;

    //! Get connection status
    DLLLOCAL int status() const;

    //! Get the URL of the currently connected server
    DLLLOCAL QoreStringNode* getConnectedUrl(ExceptionSink* xsink);

    //! Get the server ID
    DLLLOCAL QoreStringNode* getServerId(ExceptionSink* xsink);

    //! Get the client ID assigned by the server
    DLLLOCAL int64 getClientId(ExceptionSink* xsink);

    //! Get the client IP as seen by the server
    DLLLOCAL QoreStringNode* getClientIp(ExceptionSink* xsink);

    //! Get round-trip time to the server in milliseconds
    DLLLOCAL QoreValue getRtt(ExceptionSink* xsink);

    //! Get maximum payload size allowed by the server
    DLLLOCAL int64 getMaxPayload(ExceptionSink* xsink);

    //! Check if the server supports message headers
    DLLLOCAL bool hasHeaderSupport(ExceptionSink* xsink);

    //! Get the local IP and port used for the connection
    DLLLOCAL QoreHashNode* getLocalIpAndPort(ExceptionSink* xsink);

    //! Check if the connection is reconnecting
    DLLLOCAL bool isReconnecting() const;

    //! Check if the connection is draining
    DLLLOCAL bool isDraining() const;

    //! Get the number of bytes buffered for write
    DLLLOCAL int buffered() const;

    //! Get connection statistics
    DLLLOCAL QoreHashNode* getStats(ExceptionSink* xsink);

    //! Get list of known server URLs
    DLLLOCAL QoreListNode* getServers(ExceptionSink* xsink);

    //! Get list of discovered server URLs
    DLLLOCAL QoreListNode* getDiscoveredServers(ExceptionSink* xsink);

    //! Force reconnect to another server
    DLLLOCAL int reconnect(ExceptionSink* xsink);

    //! Get comprehensive connection info
    DLLLOCAL QoreHashNode* getConnectionInfo(ExceptionSink* xsink);

    //! Create a microservice on this connection
    DLLLOCAL QoreNatsMicroService* createMicroService(const QoreHashNode* config,
        QoreProgram* pgm, ExceptionSink* xsink);

    //! Get the raw natsConnection pointer
    DLLLOCAL natsConnection* getConnection() const { return conn; }

private:
    //! the process that created the object; see NatsCreatorProcess
    NatsCreatorProcess creator;
    natsConnection* conn = nullptr;
    natsOptions* opts = nullptr;
    NatsCallbackContext* cb_ctx = nullptr;
    //! the microservices created on the connection, which closing or destroying it releases
    std::shared_ptr<NatsMicroServiceTracker> services = std::make_shared<NatsMicroServiceTracker>();
    //! makes the connections under the network sandbox of the creating code, if a sandbox governs it
    /** destroyed after the C client connection, whose reconnect thread uses it
    */
    std::unique_ptr<NatsSandboxDialer> dialer;
    //! the connect timeout option, for the dialer (0 = the default)
    int64 connect_timeout_ms = 0;
    //! the IP resolution order option, for the dialer (0 = any)
    int ip_resolution_order = 0;
    //! the no_randomize option, for the dialer
    bool no_randomize = false;
    //! true if user information was configured: in a server URL, or with the token, username or password options
    bool has_userinfo = false;
    //! true if the module required TLS (the tls option, or a TLS URL); the server URLs then have the tls scheme
    bool module_tls = false;
    //! maximum size in bytes of a single received message payload (0 = no limit)
    int64 max_message_size = 0;

    //! The replies to the requests of the connection, shared with the callback of the reply subscription
    struct ReplyMux {
        QoreThreadLock m;
        //! broadcast when a reply arrives
        QoreCondition cond;
        //! the reply subject prefix: "<inbox>."
        std::string prefix;
        //! the reply of each waiting request by its reply subject token; nullptr until the reply arrives
        std::map<std::string, natsMsg*> replies;

        DLLLOCAL ~ReplyMux() {
            for (auto& i : replies) {
                if (i.second) {
                    natsMsg_Destroy(i.second);
                }
            }
        }
    };
    //! the replies of the requests; created with the reply subscription by the first request
    std::shared_ptr<ReplyMux> reply_mux;
    //! the subscription that receives the replies of all requests (<inbox>.*)
    natsSubscription* reply_sub = nullptr;
    //! serializes the creation of the reply subscription
    QoreThreadLock reply_init_lock;
    //! the counter for the reply subject tokens
    std::atomic<int64> reply_counter{0};

    //! Returns the replies of the requests, creating the reply subscription with the first request
    DLLLOCAL std::shared_ptr<ReplyMux> getReplyMux(ExceptionSink* xsink);

    //! Delivers a reply to the request waiting for it; called on a cnats delivery thread
    static void replyHandler(natsConnection* nc, natsSubscription* sub, natsMsg* msg, void* closure);

    //! Releases the reply callback's reference to the replies when the reply subscription is complete
    static void replyComplete(void* closure);

    //! Closes the connection and releases its microservices; see close()
    DLLLOCAL void closeIntern();

    //! Returns the connected URL without user information
    /** The C client rebuilds the URL with the user information that it was given, which cannot be told from the host
        in every case (an empty user name drops the \c '@'), so the result is built from the scheme, a
        \c "<masked>@" marker if user information was configured, and the host and port of the server in the C
        client's server list (which never has user information)

        @param full the URL that the C client returns
    */
    DLLLOCAL std::string getSafeConnectedUrl(const char* full);

    //! Configure options from a hash
    /** @param options the options
        @param pgm the Program of the code that creates the connection, for the process-wide TLS verification mode
        @param xsink the exception sink
    */
    DLLLOCAL int configureOptions(const QoreHashNode* options, QoreProgram* pgm, ExceptionSink* xsink);

    //! Requires TLS if a server URL has the \c tls or \c natss scheme; for a connection without \c tls options
    /** The client then never connects without TLS; the server is verified unless the process-wide TLS verification
        mode is \c TlsVerifyMode::Tolerant (see nats_global_tls_verify_tolerant()), and the host name of a single
        server is verified also with a C client library built without forced host name verification

        @param url the URL, or nullptr
        @param servers the \c servers option, or nullptr
        @param pgm the Program of the code that creates the connection, or nullptr for the current Program
        @param xsink the exception sink

        @return 0 for OK, -1 if an exception was raised
    */
    DLLLOCAL int setupImplicitTls(const char* url, const QoreListNode* servers, QoreProgram* pgm,
            ExceptionSink* xsink);

    //! Installs the sandbox dialer if a sandbox governs the creating code; see NatsSandboxDialer
    DLLLOCAL int setupDialer(ExceptionSink* xsink);

    //! Connects to the server, reporting an exception that the dialer raised for the first connection
    DLLLOCAL void connect(const char* url, ExceptionSink* xsink);

    //! Setup callbacks from options hash
    DLLLOCAL int setupCallbacks(const QoreHashNode* options, QoreProgram* pgm,
        ExceptionSink* xsink);

    //! Static C callback handlers
    static void disconnectHandler(natsConnection* nc, void* closure);
    static void reconnectHandler(natsConnection* nc, void* closure);
    static void closedHandler(natsConnection* nc, void* closure);
    static void errorHandler(natsConnection* nc, natsSubscription* sub,
        natsStatus err, void* closure);
    static void lameDuckHandler(natsConnection* nc, void* closure);
    static void discoveredServersHandler(natsConnection* nc, void* closure);

    //! Helper to execute a callback from a C thread under the sandbox of the code that registered it
    static void execCallback(const NatsCallbackContext* ctx, ResolvedCallReferenceNode* cb,
        QoreListNode* args = nullptr);

    // non-copyable
    QoreNatsConnection(const QoreNatsConnection&) = delete;
    QoreNatsConnection& operator=(const QoreNatsConnection&) = delete;
};

#endif // _QORE_NATS_CONNECTION_H
