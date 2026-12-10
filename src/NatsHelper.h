/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file NatsHelper.h NATS helper functions */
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

#ifndef _QORE_NATS_HELPER_H
#define _QORE_NATS_HELPER_H

#include "nats-module.h"

#include <cstdarg>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

//! Raise a Qore exception from a natsStatus error code
/** @param xsink the exception sink
    @param err the Qore exception error code (e.g. "NATS-CONNECTION-ERROR")
    @param s the natsStatus error code
    @param fmt printf-style format string for the description
*/
DLLLOCAL void nats_error(ExceptionSink* xsink, const char* err, natsStatus s,
    const char* fmt, ...) QORE_PRINTF_FORMAT(4, 5);

//! Raise a Qore exception from a natsStatus error code with JetStream error code
/** @param xsink the exception sink
    @param err the Qore exception error code
    @param s the natsStatus error code
    @param jerr the JetStream-specific error code
    @param fmt printf-style format string for the description
*/
DLLLOCAL void nats_js_error(ExceptionSink* xsink, const char* err, natsStatus s,
    jsErrCode jerr, const char* fmt, ...) QORE_PRINTF_FORMAT(5, 6);

//! Raise a Qore exception from a microError
/** @param xsink the exception sink
    @param err the Qore exception error code (e.g. "NATS-MICRO-ERROR")
    @param me the microError (will be destroyed by this function)
    @param fmt printf-style format string for the description
*/
DLLLOCAL void nats_micro_error(ExceptionSink* xsink, const char* err, microError* me,
    const char* fmt, ...) QORE_PRINTF_FORMAT(4, 5);

//! Convert a natsMsg to a hash<NatsMsgInfo>
/** @param msg the NATS message (caller retains ownership)
    @param xsink the exception sink
    @return a hash<NatsMsgInfo> or nullptr on error
*/
DLLLOCAL QoreHashNode* nats_msg_to_hash(natsMsg* msg, ExceptionSink* xsink);

//! Check sandbox network access for a NATS URL
/** @param url the NATS server URL (\c nats://host:port, \c natss://host:port, \c tls://host:port or host:port): one
    URL, as the C client takes it; the host and port are parsed as the C client parses a URL (see nats_parse_url())
    @param xsink the exception sink
    @return 0 on success, -1 if access was denied
*/
DLLLOCAL int check_nats_network_access(const char* url, ExceptionSink* xsink);

//! A NATS server URL as the C client parses it
struct NatsServerUrl {
    //! the scheme in lower case; empty if the URL has none (the C client then uses \c nats)
    std::string scheme;
    //! true if the URL has user information (a user name, a password or a token)
    bool has_userinfo = false;
    //! the host name or address (an IPv6 address without its brackets)
    std::string host;
    //! the port
    int port = 4222;

    //! Returns true if the scheme requires TLS (\c tls or \c natss, in any case)
    DLLLOCAL bool requiresTls() const {
        return scheme == "tls" || scheme == "natss";
    }
};

//! Parses one NATS server URL as the C client parses it (natsUrl_Create())
/** The C client takes the \c url option and each server of the \c servers option as one URL (a comma does not
    separate servers there): white space around it is ignored, the scheme ends at the first \c "://", the user
    information ends at the last \c '@', and the port follows the last \c ':' after the end of an IPv6 address

    The rule is the same as that of \c NatsHelper::parseUrl() in the NatsUtil module.
*/
DLLLOCAL NatsServerUrl nats_parse_url(const char* url);

//! Returns the NATS URL with its user information masked
/** The user information (a user name, a password or a token: everything before the last \c '@', as the C client
    parses it, also an empty user name or one with a comma) is replaced with \c "<masked>"; the scheme, host and port
    are kept.  Every error message that names a URL uses it.

    The rule is the same as that of \c NatsHelper::getSafeUrl() in the NatsUtil module.

    @param url the URL
    @return the URL for messages
*/
DLLLOCAL std::string nats_safe_url(const char* url);

//! Returns true if the NATS URL has the \c tls or \c natss scheme (see nats_parse_url())
DLLLOCAL bool nats_url_requires_tls(const char* url);

//! Returns true if the process-wide TLS verification mode of %Qore is \c TlsVerifyMode::Tolerant
/** The mode is read with \c Qore::get_global_tls_verify_mode() in the given Program (or the current Program if
    \a pgm is nullptr); with a %Qore that has no process-wide mode, or a Program without the function, it returns
    false, so that the server is verified

    @param pgm the Program of the code that creates the connection, or nullptr for the current Program
*/
DLLLOCAL bool nats_global_tls_verify_tolerant(QoreProgram* pgm);

//! Makes the TCP connections of a NATS connection under the network sandbox of the code that created it
/** The NATS C client makes the first connection of a NATS connection on the thread that creates it, and every
    reconnection on its own reconnect thread, which %Qore did not start: to the configured servers, and to the servers
    that the cluster reports (discovered servers), whose addresses come from the server.  When a sandbox governs the
    code that creates the connection, the dialer is installed as the client's proxy connection handler, so that every
    connection is made under that sandbox, on whatever thread: the host name is resolved, and each address is checked
    against the network policy before it is connected to, exactly like the first connection.

    The dialer must outlive the C client connection, whose reconnect thread uses it; natsConnection_Destroy() joins
    that thread.
*/
class NatsSandboxDialer {
public:
    //! Captures the sandbox of the current thread
    /** @param timeout_ms the connect timeout of the connection (\c connect_timeout_ms); 0 for the C client's default
        @param order_ip the IP resolution order of the connection (\c ip_resolution_order): 4, 6, 46, 64, or 0 for
        any
        @param no_randomize true if the addresses of a host are tried in the order that the resolver returns them
    */
    DLLLOCAL NatsSandboxDialer(int64 timeout_ms, int order_ip, bool no_randomize);

    //! Returns true if a sandbox governed the code that created the dialer
    DLLLOCAL bool isSandboxed() const {
        return sandbox.isSandboxed();
    }

    //! The C client's proxy connection handler; \a closure is the dialer
    DLLLOCAL static natsStatus connect(natsSock* fd, char* host, int port, void* closure);

    //! Moves an exception raised while the first connection was made (a cancellation) to \a xsink
    /** The first connection is made on the %Qore thread that creates the connection, which can receive the exception;
        called when natsConnection_Connect() returns, after which an exception raised on another thread is discarded
    */
    DLLLOCAL void takeException(ExceptionSink* xsink);

private:
    //! the sandbox of the code that created the connection
    QoreSandboxCapture sandbox;
    //! the connect timeout in milliseconds
    int64 timeout_ms;
    //! the IP resolution order: 4, 6, 46, 64, or 0 for any
    int order_ip;
    //! true if the addresses of a host are not shuffled
    bool no_randomize;

    //! protects pending and initial
    std::mutex m;
    //! an exception raised while the first connection was made
    std::unique_ptr<ExceptionSink> pending;
    //! true until takeException() is called
    bool initial = true;

    DLLLOCAL natsStatus connectIntern(natsSock* fd, const char* host, int port);
    DLLLOCAL natsStatus connectAddress(natsSock* fd, const struct addrinfo* ai, int64 timeout_ms,
        ExceptionSink& xsink);
    DLLLOCAL void keepException(ExceptionSink& xsink);

    // non-copyable
    NatsSandboxDialer(const NatsSandboxDialer&) = delete;
    NatsSandboxDialer& operator=(const NatsSandboxDialer&) = delete;
};

//! Checks that the code that creates a connection may read a file given in the connection options
/** The module's code runs with its own Program's options, so a file path that the calling code gives is refused with
    \c PERMISSION-DENIED if that code is restricted from the \c FILESYSTEM functional domain (for example with
    \c PO_NO_FILESYSTEM); the file-system policy of a sandbox that governs the code is checked too.  The options are
    given when the connection is created, so the creating code is judged (qore_caller_restricts_domain()): a
    connection that the host configured keeps using the host's files when it is lent to restricted code.

    @param option the name of the option, for the error message
    @param path the file path to check
    @param xsink the exception sink
    @return 0 on success, -1 if access was denied (an exception is raised)
*/
DLLLOCAL int check_nats_file_access(const char* option, const char* path, ExceptionSink* xsink);

//! Convert a kvEntry to a hash<NatsKVEntry>
/** @param entry the KV entry (caller retains ownership)
    @param xsink the exception sink
    @return a hash<NatsKVEntry> or nullptr on error
*/
DLLLOCAL QoreHashNode* nats_kv_entry_to_hash(kvEntry* entry, ExceptionSink* xsink);

//! RAII helper for natsMsg destruction
class NatsMsgHolder {
public:
    DLLLOCAL NatsMsgHolder(natsMsg* msg = nullptr) : msg(msg) {}
    DLLLOCAL ~NatsMsgHolder() {
        if (msg) {
            natsMsg_Destroy(msg);
        }
    }
    DLLLOCAL natsMsg* operator*() const { return msg; }
    DLLLOCAL natsMsg** operator&() { return &msg; }
    DLLLOCAL natsMsg* release() {
        natsMsg* rv = msg;
        msg = nullptr;
        return rv;
    }
    DLLLOCAL operator bool() const { return msg != nullptr; }

private:
    natsMsg* msg;

    // non-copyable
    NatsMsgHolder(const NatsMsgHolder&) = delete;
    NatsMsgHolder& operator=(const NatsMsgHolder&) = delete;
};

#endif // _QORE_NATS_HELPER_H
