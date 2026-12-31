/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsConnection.cpp QoreNatsConnection implementation */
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

#include "QoreNatsConnection.h"
#include "QoreNatsSubscription.h"
#include "QoreNatsJetStream.h"
#include "QoreNatsMicroService.h"

#include <chrono>
#include <climits>
#include <cstring>
#include <string>
#include <vector>

QoreNatsConnection::QoreNatsConnection(const char* url, ExceptionSink* xsink) {
    // Check sandbox network access
    if (check_nats_network_access(url, xsink)) {
        return;
    }

    // the options open the C client library
    nats_library_used();
    natsStatus s = natsOptions_Create(&opts);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to create NATS options");
        return;
    }

    s = natsOptions_SetURL(opts, url);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set NATS URL '%s'", nats_safe_url(url).c_str());
        return;
    }
    has_userinfo = nats_parse_url(url).has_userinfo;

    // a tls:// or natss:// URL requires TLS
    if (setupImplicitTls(url, nullptr, nullptr, xsink)) {
        return;
    }

    if (setupDialer(xsink)) {
        return;
    }
    connect(url, xsink);
}

QoreNatsConnection::QoreNatsConnection(const QoreHashNode* options, QoreProgram* pgm,
        ExceptionSink* xsink) {
    // the options open the C client library
    nats_library_used();
    natsStatus s = natsOptions_Create(&opts);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to create NATS options");
        return;
    }

    if (configureOptions(options, pgm, xsink)) {
        return;
    }

    // Setup callbacks (must be done before connect, requires QoreProgram)
    if (setupCallbacks(options, pgm, xsink)) {
        return;
    }

    // Get URL for sandbox check
    QoreValue url_val = options->getKeyValue("url");
    if (url_val.getType() == NT_STRING) {
        QoreStringValueHelper url(url_val);
        if (check_nats_network_access(url->c_str(), xsink)) {
            return;
        }
    }

    if (setupDialer(xsink)) {
        return;
    }
    connect(nullptr, xsink);
}

int QoreNatsConnection::setupDialer(ExceptionSink* xsink) {
    std::unique_ptr<NatsSandboxDialer> d(new NatsSandboxDialer(connect_timeout_ms, ip_resolution_order,
        no_randomize));
    if (!d->isSandboxed()) {
        // no sandbox governs the creating code: the C client connects itself
        return 0;
    }
    natsStatus s = natsOptions_SetProxyConnHandler(opts, NatsSandboxDialer::connect, d.get());
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set the connection handler");
        return -1;
    }
    dialer = std::move(d);
    return 0;
}

void QoreNatsConnection::connect(const char* url, ExceptionSink* xsink) {
    // what threads of the C client could not release, as Qore refused to register them, is released on this thread
    nats_run_deferred_releases();
    if (cb_ctx) {
        // the reference of the closed callback, which cnats posts once when the connection closes
        cb_ctx->ref();
    }
    natsStatus s = natsConnection_Connect(&conn, opts);
    if (cb_ctx && !conn) {
        // no connection was created, so no closed callback will be posted
        cb_ctx->release();
    }
    if (dialer) {
        // a cancellation of the first connection is reported as such
        dialer->takeException(xsink);
    }
    if (s != NATS_OK && !*xsink) {
        if (url) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to connect to '%s'", nats_safe_url(url).c_str());
        } else {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to connect");
        }
    }
}

QoreNatsConnection::~QoreNatsConnection() {
    if (creator.isForkedChild()) {
        // the connection, its reply subscription, its options and its callback context belong to the parent: the C
        // client would join the connection's threads, which do not exist here, and the parent's pending callbacks
        // hold references to the context (see NatsCreatorProcess)
        return;
    }
    // the microservices of the connection are released before the connection is destroyed
    closeIntern();
    if (reply_sub) {
        // the reply callback releases its reference to the replies when the subscription is complete
        natsSubscription_Unsubscribe(reply_sub);
        natsSubscription_Destroy(reply_sub);
        reply_sub = nullptr;
    }
    if (conn) {
        natsConnection_Destroy(conn);
        conn = nullptr;
    }
    if (opts) {
        natsOptions_Destroy(opts);
        opts = nullptr;
    }
    if (cb_ctx) {
        // the closed callback that cnats posted when the connection was destroyed can still be pending; it releases
        // its own reference
        cb_ctx->release();
        cb_ctx = nullptr;
    }
}

void NatsCallbackContext::release() {
    int prev = refs.fetch_sub(1);
    assert(prev > 0);
    if (prev > 1) {
        return;
    }
    // the last reference can be released on the cnats callback thread, which is registered with Qore for it
    NatsThreadRegistration reg;
    if (!reg) {
        // the process ends (exit() has begun) or no thread number is free: the closures and the Program are
        // released by a Qore thread later
        nats_defer_release([] (void* ctx) { static_cast<NatsCallbackContext*>(ctx)->destroy(); }, this);
        return;
    }
    destroy();
}

void NatsCallbackContext::destroy() {
    {
        // the closures are released under the sandbox of the code that registered them, in their Program
        QoreSandboxCaptureHelper sch(sandbox);
        ExceptionSink xsink;
        {
            std::unique_ptr<QoreExternalProgramContextHelper> pch;
            if (pgm) {
                pch.reset(new QoreExternalProgramContextHelper(&xsink, pgm));
            }
            QoreProgram* p = pgm;
            pgm = nullptr;
            cleanup(&xsink);
            pgm = p;
        }
        if (pgm) {
            pgm->deref(&xsink);
            pgm = nullptr;
        }
        // an exception raised by releasing a closure cannot be reported to a caller
        xsink.clear();
    }
    delete this;
}

int QoreNatsConnection::setupImplicitTls(const char* url, const QoreListNode* servers, QoreProgram* pgm,
        ExceptionSink* xsink) {
    // the url option and each server of the servers option is one URL, as the C client takes them
    std::vector<NatsServerUrl> srvs;
    if (url) {
        srvs.push_back(nats_parse_url(url));
    }
    if (servers) {
        for (size_t i = 0, e = servers->size(); i < e; ++i) {
            QoreValue sv = servers->retrieveEntry(i);
            if (sv.getType() == NT_STRING) {
                QoreStringValueHelper str(sv);
                srvs.push_back(nats_parse_url(str->c_str()));
            }
        }
    }
    bool tls = false;
    for (const NatsServerUrl& srv : srvs) {
        if (srv.requiresTls()) {
            tls = true;
            break;
        }
    }
    if (!tls) {
        return 0;
    }

    // the C client then refuses a server that does not support TLS before it sends anything
    natsStatus s = natsOptions_SetSecure(opts, true);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-TLS-ERROR", s, "failed to enable TLS");
        return -1;
    }
    module_tls = true;
    if (nats_global_tls_verify_tolerant(pgm)) {
        s = natsOptions_SkipServerVerification(opts, true);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-TLS-ERROR", s, "failed to set skip server verification");
            return -1;
        }
    } else if (!QORE_NATS_FORCED_HOST_VERIFY) {
        // the C client verifies the host name of each server only if it was built so; otherwise it verifies only an
        // expected host name, the same for every server, also for the servers that the cluster reports: it is the
        // host of the configured servers, and with servers of different hosts their names cannot be verified
        const std::string& host = srvs[0].host;
        for (const NatsServerUrl& srv : srvs) {
            if (srv.host != host) {
                xsink->raiseException("NATS-TLS-ERROR", "the host names of TLS servers with different hosts ('%s' "
                    "and '%s') cannot be verified with a NATS C client library that does not verify the host name "
                    "of each server; give the 'tls' option with 'expected_hostname', or use a library built with "
                    "NATS_BUILD_TLS_FORCE_HOST_VERIFY", host.c_str(), srv.host.c_str());
                return -1;
            }
        }
        s = natsOptions_SetExpectedHostname(opts, host.c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-TLS-ERROR", s, "failed to set expected hostname");
            return -1;
        }
    }
    // with a library that verifies the host name of each server, no expected host name is set, so that each server
    // (also one that the cluster reports) is verified for its own host
    return 0;
}

int QoreNatsConnection::configureOptions(const QoreHashNode* options, QoreProgram* pgm, ExceptionSink* xsink) {
    natsStatus s;

    // URL
    QoreValue v = options->getKeyValue("url");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper url(v);
        s = natsOptions_SetURL(opts, url->c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set URL");
            return -1;
        }
    }

    // Token auth
    v = options->getKeyValue("token");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper token(v);
        s = natsOptions_SetToken(opts, token->c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-AUTH-ERROR", s, "failed to set token");
            return -1;
        }
    }

    // Username/password auth
    v = options->getKeyValue("username");
    QoreValue pw = options->getKeyValue("password");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper user(v);
        if (pw.getType() == NT_STRING) {
            QoreStringValueHelper password(pw);
            s = natsOptions_SetUserInfo(opts, user->c_str(), password->c_str());
        } else {
            s = natsOptions_SetUserInfo(opts, user->c_str(), nullptr);
        }
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-AUTH-ERROR", s, "failed to set user info");
            return -1;
        }
    }

    // NKey seed file
    v = options->getKeyValue("nkey_seed");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper seed(v);
        if (check_nats_file_access("nkey_seed", seed->c_str(), xsink)) {
            return -1;
        }
        QoreValue nkey_pub = options->getKeyValue("nkey_pub");
        QoreStringValueHelper pub(nkey_pub);
        s = natsOptions_SetNKeyFromSeed(opts,
            nkey_pub.getType() == NT_STRING
                ? pub->c_str()
                : nullptr,
            seed->c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-AUTH-ERROR", s, "failed to set NKey seed");
            return -1;
        }
    }

    // Credentials file
    v = options->getKeyValue("credentials");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper credentials(v);
        if (check_nats_file_access("credentials", credentials->c_str(), xsink)) {
            return -1;
        }
        s = natsOptions_SetUserCredentialsFromFiles(opts,
            credentials->c_str(), nullptr);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-AUTH-ERROR", s, "failed to set credentials file");
            return -1;
        }
    }

    // Connection name
    v = options->getKeyValue("name");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper name(v);
        s = natsOptions_SetName(opts, name->c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set connection name");
            return -1;
        }
    }

    // Connect timeout
    v = options->getKeyValue("connect_timeout_ms");
    if (v.getType() == NT_INT) {
        connect_timeout_ms = v.getAsBigInt();
        s = natsOptions_SetTimeout(opts, v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set connect timeout");
            return -1;
        }
    }

    // Reconnect wait
    v = options->getKeyValue("reconnect_wait_ms");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetReconnectWait(opts, v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set reconnect wait");
            return -1;
        }
    }

    // Max reconnect attempts
    v = options->getKeyValue("max_reconnect");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetMaxReconnect(opts, (int)v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set max reconnect");
            return -1;
        }
    }

    // Ping interval
    v = options->getKeyValue("ping_interval");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetPingInterval(opts, v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set ping interval");
            return -1;
        }
    }

    // Max pings out
    v = options->getKeyValue("max_pings_out");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetMaxPingsOut(opts, (int)v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set max pings out");
            return -1;
        }
    }

    // No randomize
    v = options->getKeyValue("no_randomize");
    if (v.getType() == NT_BOOLEAN && v.getAsBool()) {
        no_randomize = true;
        s = natsOptions_SetNoRandomize(opts, true);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set no randomize");
            return -1;
        }
    }

    // Multiple server URLs
    v = options->getKeyValue("servers");
    if (v.getType() == NT_LIST) {
        const QoreListNode* servers = v.get<const QoreListNode>();
        int count = (int)servers->size();
        if (count > 0) {
            std::vector<const char*> srv_arr(count);
            std::vector<std::string> server_storage;
            server_storage.reserve(count);
            for (int i = 0; i < count; ++i) {
                QoreValue sv = servers->retrieveEntry(i);
                if (sv.getType() == NT_STRING) {
                    QoreStringValueHelper str(sv);
                    server_storage.emplace_back(str->c_str(), str->size());
                    srv_arr[i] = server_storage.back().c_str();
                } else {
                    srv_arr[i] = "";
                }
            }
            // Sandbox check each server URL
            for (int i = 0; i < count; ++i) {
                if (srv_arr[i][0] && check_nats_network_access(srv_arr[i], xsink)) {
                    return -1;
                }
            }
            s = natsOptions_SetServers(opts, srv_arr.data(), count);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set servers");
                return -1;
            }
        }
    }

    // No echo
    v = options->getKeyValue("no_echo");
    if (v.getType() == NT_BOOLEAN) {
        s = natsOptions_SetNoEcho(opts, v.getAsBool());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set no echo");
            return -1;
        }
    }

    // Send as soon as possible (low-latency mode)
    v = options->getKeyValue("send_asap");
    if (v.getType() == NT_BOOLEAN) {
        s = natsOptions_SetSendAsap(opts, v.getAsBool());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set send asap");
            return -1;
        }
    }

    // Allow reconnect
    v = options->getKeyValue("allow_reconnect");
    if (v.getType() == NT_BOOLEAN) {
        s = natsOptions_SetAllowReconnect(opts, v.getAsBool());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to set allow reconnect");
            return -1;
        }
    }

    // Reconnect jitter
    {
        QoreValue jitter = options->getKeyValue("reconnect_jitter_ms");
        QoreValue jitterTls = options->getKeyValue("reconnect_jitter_tls_ms");
        if (jitter.getType() == NT_INT || jitterTls.getType() == NT_INT) {
            s = natsOptions_SetReconnectJitter(opts,
                jitter.getType() == NT_INT ? jitter.getAsBigInt() : 0,
                jitterTls.getType() == NT_INT ? jitterTls.getAsBigInt() : 0);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                    "failed to set reconnect jitter");
                return -1;
            }
        }
    }

    // Reconnect buffer size
    v = options->getKeyValue("reconnect_buf_size");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetReconnectBufSize(opts, (int)v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set reconnect buffer size");
            return -1;
        }
    }

    // Max pending messages (0 = leave nats.c default)
    v = options->getKeyValue("max_pending_msgs");
    if (v.getType() == NT_INT) {
        int64 val = v.getAsBigInt();
        if (val < 0 || val > INT_MAX) {
            xsink->raiseException("NATS-CONNECTION-ERROR",
                "max_pending_msgs must be between 0 and %d; got " QLLD, INT_MAX, val);
            return -1;
        }
        if (val != 0) {
            s = natsOptions_SetMaxPendingMsgs(opts, (int)val);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                    "failed to set max pending messages");
                return -1;
            }
        }
    }

    // Max pending bytes (0 = leave nats.c default)
    v = options->getKeyValue("max_pending_bytes");
    if (v.getType() == NT_INT) {
        int64 val = v.getAsBigInt();
        if (val < 0) {
            xsink->raiseException("NATS-CONNECTION-ERROR",
                "max_pending_bytes must not be negative; got " QLLD, val);
            return -1;
        }
        if (val != 0) {
            s = natsOptions_SetMaxPendingBytes(opts, val);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                    "failed to set max pending bytes");
                return -1;
            }
        }
    }

    // Max single received message payload size in bytes (0 = no limit)
    v = options->getKeyValue("max_message_size");
    if (v.getType() == NT_INT) {
        int64 mms = v.getAsBigInt();
        if (mms < 0) {
            xsink->raiseException("NATS-CONNECTION-ERROR",
                "max_message_size must not be negative; got " QLLD, mms);
            return -1;
        }
        max_message_size = mms;
    }

    // Fail requests on disconnect
    v = options->getKeyValue("fail_requests_on_disconnect");
    if (v.getType() == NT_BOOLEAN) {
        s = natsOptions_SetFailRequestsOnDisconnect(opts, v.getAsBool());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set fail requests on disconnect");
            return -1;
        }
    }

    // IP resolution order
    v = options->getKeyValue("ip_resolution_order");
    if (v.getType() == NT_INT) {
        ip_resolution_order = static_cast<int>(v.getAsBigInt());
        s = natsOptions_IPResolutionOrder(opts, ip_resolution_order);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set IP resolution order");
            return -1;
        }
    }

    // Write deadline
    v = options->getKeyValue("write_deadline_ms");
    if (v.getType() == NT_INT) {
        s = natsOptions_SetWriteDeadline(opts, v.getAsBigInt());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set write deadline");
            return -1;
        }
    }

    // Disable no responders
    v = options->getKeyValue("disable_no_responders");
    if (v.getType() == NT_BOOLEAN) {
        s = natsOptions_DisableNoResponders(opts, v.getAsBool());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to disable no responders");
            return -1;
        }
    }

    // Custom inbox prefix
    v = options->getKeyValue("custom_inbox_prefix");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper prefix(v);
        s = natsOptions_SetCustomInboxPrefix(opts, prefix->c_str());
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set custom inbox prefix");
            return -1;
        }
    }

    // TLS options
    v = options->getKeyValue("tls");
    if (v.getType() == NT_HASH) {
        const QoreHashNode* tls = v.get<const QoreHashNode>();

        s = natsOptions_SetSecure(opts, true);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-TLS-ERROR", s, "failed to enable TLS");
            return -1;
        }
        module_tls = true;

        QoreValue ca = tls->getKeyValue("ca_cert");
        if (ca.getType() == NT_STRING) {
            QoreStringValueHelper ca_str(ca);
            if (check_nats_file_access("tls.ca_cert", ca_str->c_str(), xsink)) {
                return -1;
            }
            s = natsOptions_LoadCATrustedCertificates(opts,
                ca_str->c_str());
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s, "failed to load CA certificates");
                return -1;
            }
        }

        QoreValue cert = tls->getKeyValue("client_cert");
        QoreValue key = tls->getKeyValue("client_key");
        if (cert.getType() == NT_STRING && key.getType() == NT_STRING) {
            QoreStringValueHelper cert_str(cert);
            QoreStringValueHelper key_str(key);
            if (check_nats_file_access("tls.client_cert", cert_str->c_str(), xsink)) {
                return -1;
            }
            if (check_nats_file_access("tls.client_key", key_str->c_str(), xsink)) {
                return -1;
            }
            s = natsOptions_LoadCertificatesChain(opts,
                cert_str->c_str(),
                key_str->c_str());
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s,
                    "failed to load client certificate/key");
                return -1;
            }
        }

        QoreValue skip = tls->getKeyValue("skip_verify");
        if (skip.getType() == NT_BOOLEAN && skip.getAsBool()) {
            s = natsOptions_SkipServerVerification(opts, true);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s,
                    "failed to set skip server verification");
                return -1;
            }
        }

        // TLS cipher list (TLSv1.2 and below)
        QoreValue ciphers = tls->getKeyValue("ciphers");
        if (ciphers.getType() == NT_STRING) {
            QoreStringValueHelper cipher_str(ciphers);
            s = natsOptions_SetCiphers(opts, cipher_str->c_str());
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s, "failed to set TLS ciphers");
                return -1;
            }
        }

        // TLS cipher suites (TLSv1.3)
        QoreValue suites = tls->getKeyValue("cipher_suites");
        if (suites.getType() == NT_STRING) {
            QoreStringValueHelper suite_str(suites);
            s = natsOptions_SetCipherSuites(opts, suite_str->c_str());
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s, "failed to set TLS cipher suites");
                return -1;
            }
        }

        // Expected hostname in server certificate
        QoreValue hostname = tls->getKeyValue("expected_hostname");
        if (hostname.getType() == NT_STRING) {
            QoreStringValueHelper hostname_str(hostname);
            s = natsOptions_SetExpectedHostname(opts,
                hostname_str->c_str());
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s,
                    "failed to set expected hostname");
                return -1;
            }
        }

        // TLS handshake first
        QoreValue hsfirst = tls->getKeyValue("tls_handshake_first");
        if (hsfirst.getType() == NT_BOOLEAN && hsfirst.getAsBool()) {
            s = natsOptions_TLSHandshakeFirst(opts);
            if (s != NATS_OK) {
                nats_error(xsink, "NATS-TLS-ERROR", s,
                    "failed to set TLS handshake first");
                return -1;
            }
        }
    }

    // user information configured, for getSafeConnectedUrl()
    {
        QoreValue url_val = options->getKeyValue("url");
        if (url_val.getType() == NT_STRING) {
            QoreStringValueHelper str(url_val);
            if (nats_parse_url(str->c_str()).has_userinfo) {
                has_userinfo = true;
            }
        }
        QoreValue servers_val = options->getKeyValue("servers");
        if (servers_val.getType() == NT_LIST) {
            ConstListIterator i(servers_val.get<const QoreListNode>());
            while (i.next()) {
                if (i.getValue().getType() == NT_STRING) {
                    QoreStringValueHelper str(i.getValue());
                    if (nats_parse_url(str->c_str()).has_userinfo) {
                        has_userinfo = true;
                    }
                }
            }
        }
        for (const char* key : {"token", "username", "password"}) {
            if (options->getKeyValue(key).getType() == NT_STRING) {
                has_userinfo = true;
            }
        }
    }

    if (options->getKeyValue("tls").getType() != NT_HASH) {
        // without tls options, a tls:// or natss:// server URL requires TLS
        QoreValue url_val = options->getKeyValue("url");
        QoreValue servers_val = options->getKeyValue("servers");
        QoreStringValueHelper url_str(url_val);
        if (setupImplicitTls(url_val.getType() == NT_STRING ? url_str->c_str() : nullptr,
                servers_val.getType() == NT_LIST ? servers_val.get<const QoreListNode>() : nullptr, pgm, xsink)) {
            return -1;
        }
    }

    return 0;
}

// Helper to extract a ResolvedCallReferenceNode from a hash value
static ResolvedCallReferenceNode* extract_callback(const QoreHashNode* opts,
        const char* key) {
    QoreValue v = opts->getKeyValue(key);
    if (v.getType() == NT_FUNCREF || v.getType() == NT_RUNTIME_CLOSURE) {
        return dynamic_cast<ResolvedCallReferenceNode*>(v.getInternalNode());
    }
    return nullptr;
}

int QoreNatsConnection::setupCallbacks(const QoreHashNode* options, QoreProgram* pgm,
        ExceptionSink* xsink) {
    // Check if any callbacks are provided
    ResolvedCallReferenceNode* disc = extract_callback(options, "on_disconnect");
    ResolvedCallReferenceNode* recon = extract_callback(options, "on_reconnect");
    ResolvedCallReferenceNode* closed = extract_callback(options, "on_closed");
    ResolvedCallReferenceNode* err = extract_callback(options, "on_error");
    ResolvedCallReferenceNode* lame = extract_callback(options, "on_lame_duck");
    ResolvedCallReferenceNode* discovered = extract_callback(options, "on_discovered_servers");

    if (!disc && !recon && !closed && !err && !lame && !discovered) {
        return 0;  // No callbacks
    }

    // Create callback context
    cb_ctx = new NatsCallbackContext();
    cb_ctx->pgm = pgm;
    if (cb_ctx->pgm) {
        cb_ctx->pgm->ref();
    }

    natsStatus s;

    if (disc) {
        cb_ctx->on_disconnect = disc->refRefSelf();
        s = natsOptions_SetDisconnectedCB(opts, disconnectHandler, cb_ctx);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set disconnect callback");
            return -1;
        }
    }

    if (recon) {
        cb_ctx->on_reconnect = recon->refRefSelf();
        s = natsOptions_SetReconnectedCB(opts, reconnectHandler, cb_ctx);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set reconnect callback");
            return -1;
        }
    }

    if (closed) {
        cb_ctx->on_closed = closed->refRefSelf();
    }
    // the closed callback is always registered: it releases its reference to the context (see NatsCallbackContext)
    s = natsOptions_SetClosedCB(opts, closedHandler, cb_ctx);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s,
            "failed to set closed callback");
        return -1;
    }

    if (err) {
        cb_ctx->on_error = err->refRefSelf();
        s = natsOptions_SetErrorHandler(opts, errorHandler, cb_ctx);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set error handler");
            return -1;
        }
    }

    if (lame) {
        cb_ctx->on_lame_duck = lame->refRefSelf();
        s = natsOptions_SetLameDuckModeCB(opts, lameDuckHandler, cb_ctx);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set lame duck callback");
            return -1;
        }
    }

    if (discovered) {
        cb_ctx->on_discovered_servers = discovered->refRefSelf();
        s = natsOptions_SetDiscoveredServersCB(opts, discoveredServersHandler, cb_ctx);
        if (s != NATS_OK) {
            nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                "failed to set discovered servers callback");
            return -1;
        }
    }

    return 0;
}

void QoreNatsConnection::execCallback(const NatsCallbackContext* ctx, ResolvedCallReferenceNode* cb,
        QoreListNode* args) {
    if (!cb || !ctx->pgm) {
        return;
    }
    // Register this (nats.c) thread with the Qore runtime
    NatsThreadRegistration reg;
    if (!reg) {
        // the process ends (exit() has begun) or no thread number is free: the callback cannot run
        return;
    }
    // the callback, and the release of anything it leaves behind, runs under the sandbox of the code that
    // registered it
    QoreSandboxCaptureHelper sch(ctx->sandbox);

    ExceptionSink xsink;
    QoreExternalProgramContextHelper pch(&xsink, ctx->pgm);
    if (!xsink) {
        if (args) {
            cb->execValue(args, &xsink).discard(&xsink);
        } else {
            ReferenceHolder<QoreListNode> empty_args(new QoreListNode(autoTypeInfo), &xsink);
            cb->execValue(*empty_args, &xsink).discard(&xsink);
        }
    }
    // Exceptions from callbacks cannot be propagated - just clear them
    if (xsink) {
        xsink.clear();
    }
}

void QoreNatsConnection::disconnectHandler(natsConnection* nc, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
    execCallback(ctx, ctx->on_disconnect);
}

void QoreNatsConnection::reconnectHandler(natsConnection* nc, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
    execCallback(ctx, ctx->on_reconnect);
}

void QoreNatsConnection::closedHandler(natsConnection* nc, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
#ifdef DEBUG
    nats_debug_closed_callback_begin();
#endif
    execCallback(ctx, ctx->on_closed);
    // the closed callback is the last callback of the connection
    ctx->release();
#ifdef DEBUG
    nats_debug_closed_callback_end();
#endif
}

void QoreNatsConnection::errorHandler(natsConnection* nc, natsSubscription* sub,
        natsStatus err, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
    if (!ctx->on_error || !ctx->pgm) {
        return;
    }
    NatsThreadRegistration reg;
    if (!reg) {
        // as in execCallback()
        return;
    }
    // the callback, and the release of anything it leaves behind, runs under the sandbox of the code that
    // registered it
    QoreSandboxCaptureHelper sch(ctx->sandbox);

    ExceptionSink xsink;
    QoreExternalProgramContextHelper pch(&xsink, ctx->pgm);
    if (!xsink) {
        ReferenceHolder<QoreListNode> args(new QoreListNode(autoTypeInfo), &xsink);
        args->push(new QoreStringNode(natsStatus_GetText(err)), &xsink);
        if (!xsink) {
            ctx->on_error->execValue(*args, &xsink).discard(&xsink);
        }
    }
    if (xsink) {
        xsink.clear();
    }
}

void QoreNatsConnection::lameDuckHandler(natsConnection* nc, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
    execCallback(ctx, ctx->on_lame_duck);
}

void QoreNatsConnection::discoveredServersHandler(natsConnection* nc, void* closure) {
    NatsCallbackContext* ctx = static_cast<NatsCallbackContext*>(closure);
    execCallback(ctx, ctx->on_discovered_servers);
}

int QoreNatsConnection::publish(const char* subject, const void* data, int data_len,
        ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-PUBLISH-ERROR", "not connected");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }
    natsStatus s = natsConnection_Publish(conn, subject, data, data_len);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-PUBLISH-ERROR", s,
            "failed to publish to subject '%s'", subject);
        return -1;
    }
    return 0;
}

int QoreNatsConnection::publishMsg(const char* subject, const void* data, int data_len,
        const QoreHashNode* headers, ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-PUBLISH-ERROR", "not connected");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    natsMsg* msg = nullptr;
    natsStatus s = natsMsg_Create(&msg, subject, nullptr, (const char*)data, data_len);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-PUBLISH-ERROR", s, "failed to create message");
        return -1;
    }
    NatsMsgHolder holder(msg);

    // Set headers
    if (headers) {
        ConstHashIterator hi(headers);
        while (hi.next()) {
            QoreValue val = hi.get();
            if (val.getType() == NT_STRING) {
                QoreStringValueHelper str(val);
                s = natsMsgHeader_Set(msg, hi.getKey(), str->c_str());
                if (s != NATS_OK) {
                    nats_error(xsink, "NATS-PUBLISH-ERROR", s,
                        "failed to set header '%s'", hi.getKey());
                    return -1;
                }
            }
        }
    }

    s = natsConnection_PublishMsg(conn, msg);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-PUBLISH-ERROR", s,
            "failed to publish message to subject '%s'", subject);
        return -1;
    }
    return 0;
}

std::shared_ptr<QoreNatsConnection::ReplyMux> QoreNatsConnection::getReplyMux(ExceptionSink* xsink) {
    AutoLocker al(reply_init_lock);
    if (reply_mux) {
        return reply_mux;
    }

    natsInbox* inbox = nullptr;
    natsStatus s = natsInbox_Create(&inbox);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-REQUEST-ERROR", s, "failed to create the reply inbox");
        return nullptr;
    }
    std::shared_ptr<ReplyMux> mux = std::make_shared<ReplyMux>();
    mux->prefix = std::string(inbox) + ".";
    natsInbox_Destroy(inbox);

    // the callback keeps a reference to the replies until the subscription is complete
    std::shared_ptr<ReplyMux>* closure = new std::shared_ptr<ReplyMux>(mux);
    std::string subject = mux->prefix + "*";
    s = natsConnection_Subscribe(&reply_sub, conn, subject.c_str(), replyHandler, closure);
    if (s != NATS_OK) {
        delete closure;
        reply_sub = nullptr;
        nats_error(xsink, "NATS-REQUEST-ERROR", s, "failed to subscribe to the reply inbox");
        return nullptr;
    }
    s = natsSubscription_SetOnCompleteCB(reply_sub, replyComplete, closure);
    if (s != NATS_OK) {
        // the callback can still run until the subscription is complete, which is then not reported, so its closure
        // is not freed
        natsSubscription_Unsubscribe(reply_sub);
        natsSubscription_Destroy(reply_sub);
        reply_sub = nullptr;
        nats_error(xsink, "NATS-REQUEST-ERROR", s, "failed to set up the reply subscription");
        return nullptr;
    }
    reply_mux = mux;
    return mux;
}

void QoreNatsConnection::replyHandler(natsConnection* nc, natsSubscription* sub, natsMsg* msg, void* closure) {
    ReplyMux& mux = **static_cast<std::shared_ptr<ReplyMux>*>(closure);
    const char* subject = natsMsg_GetSubject(msg);
    if (!subject || strncmp(subject, mux.prefix.c_str(), mux.prefix.size())) {
        natsMsg_Destroy(msg);
        return;
    }
    std::string token(subject + mux.prefix.size());
    AutoLocker al(mux.m);
    auto i = mux.replies.find(token);
    if (i == mux.replies.end() || i->second) {
        // the request is no longer waiting (it timed out or was cancelled), or it already has its reply
        natsMsg_Destroy(msg);
        return;
    }
    i->second = msg;
    mux.cond.broadcast();
}

void QoreNatsConnection::replyComplete(void* closure) {
    delete static_cast<std::shared_ptr<ReplyMux>*>(closure);
}

QoreHashNode* QoreNatsConnection::request(const char* subject, const void* data,
        int data_len, int64 timeout_ms, ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-REQUEST-ERROR", "not connected");
        return nullptr;
    }

    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    // the request is published once; its reply is delivered by the reply subscription
    std::shared_ptr<ReplyMux> mux = getReplyMux(xsink);
    if (!mux) {
        return nullptr;
    }
    std::string token = std::to_string(++reply_counter);
    std::string reply_subject = mux->prefix + token;
    {
        AutoLocker al(mux->m);
        mux->replies[token] = nullptr;
    }
    // the request stops waiting when this call returns: a later reply is dropped
    struct WaitingRequest {
        ReplyMux& mux;
        const std::string& token;

        ~WaitingRequest() {
            AutoLocker al(mux.m);
            auto i = mux.replies.find(token);
            if (i != mux.replies.end()) {
                if (i->second) {
                    natsMsg_Destroy(i->second);
                }
                mux.replies.erase(i);
            }
        }
    } waiting_request{*mux, token};

    natsStatus s = natsConnection_PublishRequest(conn, subject, reply_subject.c_str(), data, data_len);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-REQUEST-ERROR", s, "request to subject '%s' failed", subject);
        return nullptr;
    }

    // wait for the reply; the wait ends as soon as the thread is cancelled or its Program is interrupted
    natsMsg* reply = nullptr;
    {
        auto deadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
        AutoLocker al(mux->m);
        while (!(reply = mux->replies[token])) {
            int64 remaining = std::chrono::duration_cast<std::chrono::microseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) {
                xsink->raiseException("NATS-TIMEOUT-ERROR",
                    "request to subject '%s' timed out after %lld ms",
                    subject, timeout_ms);
                return nullptr;
            }
            // rounded up, so that the wait does not end before the deadline
            int64 wait_ms = (remaining + 999) / 1000;
#ifdef _QORE_HAS_CANCELLABLE_POLL
            if (mux->cond.waitWithInterrupt(&mux->m, wait_ms, xsink) == QORE_COND_RESULT_INTERRUPTED) {
                return nullptr;
            }
#else
            mux->cond.wait2(&mux->m, wait_ms > QORE_IO_POLL_INTERVAL_MS ? QORE_IO_POLL_INTERVAL_MS : wait_ms);
            if (qore_check_cancel(xsink)) {
                return nullptr;
            }
#endif
        }
        // the reply is taken from the waiting request
        mux->replies[token] = nullptr;
    }

    NatsMsgHolder holder(reply);
    if (natsMsg_IsNoResponders(reply)) {
        xsink->raiseException("NATS-TIMEOUT-ERROR",
            "request to subject '%s': no responders available", subject);
        return nullptr;
    }
    if (max_message_size > 0) {
        int reply_len = natsMsg_GetDataLength(reply);
        if (reply_len > max_message_size) {
            xsink->raiseException("NATS-MESSAGE-TOO-LARGE",
                "received NATS reply payload of %d bytes exceeds maximum allowed size of " QLLD " bytes",
                reply_len, max_message_size);
            return nullptr;
        }
    }
    return nats_msg_to_hash(reply, xsink);
}

QoreNatsSubscription* QoreNatsConnection::subscribe(const char* subject,
        ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "not connected");
        return nullptr;
    }

    natsSubscription* sub = nullptr;
    natsStatus s = natsConnection_SubscribeSync(&sub, conn, subject);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s,
            "failed to subscribe to subject '%s'", subject);
        return nullptr;
    }
    return new QoreNatsSubscription(sub, max_message_size);
}

QoreNatsSubscription* QoreNatsConnection::queueSubscribe(const char* subject,
        const char* queue, ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "not connected");
        return nullptr;
    }

    natsSubscription* sub = nullptr;
    natsStatus s = natsConnection_QueueSubscribeSync(&sub, conn, subject, queue);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s,
            "failed to queue subscribe to subject '%s' queue '%s'", subject, queue);
        return nullptr;
    }
    return new QoreNatsSubscription(sub, max_message_size);
}

QoreNatsJetStream* QoreNatsConnection::jetStream(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "not connected");
        return nullptr;
    }
    QoreNatsJetStream* rv = new QoreNatsJetStream(conn, xsink, max_message_size);
    if (*xsink) {
        rv->deref(xsink);
        return nullptr;
    }
    return rv;
}

int QoreNatsConnection::drain(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }
    natsStatus s;
    {
        // an endpoint of a microservice is added either before the drain starts, so that the drain completes it, or
        // not at all (see QoreNatsMicroService::addEndpointIntern())
        std::unique_lock<std::mutex> tl = services->lock();
        s = natsConnection_Drain(conn);
    }
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to drain connection");
        return -1;
    }
    return 0;
}

void QoreNatsConnection::close() {
    if (creator.isForkedChild()) {
        // the C client would join the connection's threads, which exist only in the parent; the connection is
        // abandoned in this process, whose later calls report that it is not connected (see NatsCreatorProcess)
        conn = nullptr;
        return;
    }
    closeIntern();
}

void QoreNatsConnection::closeIntern() {
    if (!conn) {
        return;
    }
    // no microservice can be created on the connection from now on; those that have an object are released here
    std::vector<std::shared_ptr<MicroServiceState>> live = services->close();
    // closing the connection closes the subscriptions of all of its microservices, also those that drain because
    // their objects were destroyed or because cnats refused them: their delivery threads complete them once the
    // request handlers in progress return, and the done handler of each service runs then (qore#7877)
    natsConnection_Close(conn);
    for (const std::shared_ptr<MicroServiceState>& state : live) {
        QoreNatsMicroService::releaseService(*state, true);
    }
    // a request handler of a microservice, or the release of its handlers, cannot wait for the done handlers, one
    // of which waits for it to return; the services are then released when the done handlers run
    if (!QoreNatsMicroService::inServiceCallback()) {
        services->waitDone();
    }
}

int QoreNatsConnection::flush(int64 timeout_ms, ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return -1;
    }

    if (qore_check_cancel(xsink)) {
        return -1;
    }

    int64 remaining_ms = timeout_ms;

    while (true) {
        if (qore_check_cancel(xsink)) {
            return -1;
        }

        int64 effective_timeout = (remaining_ms > QORE_IO_POLL_INTERVAL_MS)
            ? QORE_IO_POLL_INTERVAL_MS : remaining_ms;

        natsStatus s = natsConnection_FlushTimeout(conn, effective_timeout);
        if (s == NATS_OK) {
            return 0;
        }

        if (s == NATS_TIMEOUT) {
            remaining_ms -= effective_timeout;
            if (remaining_ms <= 0) {
                nats_error(xsink, "NATS-CONNECTION-ERROR", s,
                    "failed to flush connection");
                return -1;
            }
            continue;
        }

        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to flush connection");
        return -1;
    }
}

bool QoreNatsConnection::isConnected() const {
    if (!conn) {
        return false;
    }
    return !natsConnection_IsClosed(conn);
}

int QoreNatsConnection::status() const {
    if (!conn) {
        return NATS_CONN_STATUS_CLOSED;
    }
    return natsConnection_Status(conn);
}

QoreStringNode* QoreNatsConnection::getConnectedUrl(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    char buf[512];
    natsStatus s = natsConnection_GetConnectedUrl(conn, buf, sizeof(buf));
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get connected URL");
        return nullptr;
    }
    // the C client returns the URL with the user information that it was given
    return new QoreStringNode(getSafeConnectedUrl(buf));
}

QoreStringNode* QoreNatsConnection::getServerId(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    char buf[256];
    natsStatus s = natsConnection_GetConnectedServerId(conn, buf, sizeof(buf));
    if (s != NATS_OK) {
        return nullptr;
    }
    return new QoreStringNode(buf);
}

int64 QoreNatsConnection::getClientId(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return -1;
    }
    uint64_t cid = 0;
    natsStatus s = natsConnection_GetClientID(conn, &cid);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get client ID");
        return -1;
    }
    return (int64)cid;
}

QoreStringNode* QoreNatsConnection::getClientIp(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    char* ip = nullptr;
    natsStatus s = natsConnection_GetClientIP(conn, &ip);
    if (s != NATS_OK || !ip) {
        return nullptr;
    }
    QoreStringNode* rv = new QoreStringNode(ip);
    free(ip);
    return rv;
}

QoreValue QoreNatsConnection::getRtt(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return QoreValue();
    }
    int64_t rtt_ns = 0;
    natsStatus s = natsConnection_GetRTT(conn, &rtt_ns);
    if (s != NATS_OK) {
        return QoreValue();
    }
    return QoreValue(rtt_ns / 1000000LL);
}

int64 QoreNatsConnection::getMaxPayload(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return -1;
    }
    return (int64)natsConnection_GetMaxPayload(conn);
}

bool QoreNatsConnection::hasHeaderSupport(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return false;
    }
    return natsConnection_HasHeaderSupport(conn) == NATS_OK;
}

QoreHashNode* QoreNatsConnection::getLocalIpAndPort(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    char* ip = nullptr;
    int port = 0;
    natsStatus s = natsConnection_GetLocalIPAndPort(conn, &ip, &port);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s,
            "failed to get local IP and port");
        return nullptr;
    }
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(autoTypeInfo), xsink);
    if (ip) {
        h->setKeyValue("ip", new QoreStringNode(ip), xsink);
        free(ip);
        if (*xsink) {
            return nullptr;
        }
    }
    if (!*xsink) {
        h->setKeyValue("port", (int64)port, xsink);
    }
    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

bool QoreNatsConnection::isReconnecting() const {
    if (!conn) {
        return false;
    }
    return natsConnection_IsReconnecting(conn);
}

bool QoreNatsConnection::isDraining() const {
    if (!conn) {
        return false;
    }
    return natsConnection_IsDraining(conn);
}

int QoreNatsConnection::buffered() const {
    if (!conn) {
        return 0;
    }
    return natsConnection_Buffered(conn);
}

QoreHashNode* QoreNatsConnection::getStats(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }
    natsStatistics* stats = nullptr;
    natsStatus s = natsStatistics_Create(&stats);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to create statistics");
        return nullptr;
    }

    s = natsConnection_GetStats(conn, stats);
    if (s != NATS_OK) {
        natsStatistics_Destroy(stats);
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get statistics");
        return nullptr;
    }

    uint64_t inMsgs = 0, inBytes = 0, outMsgs = 0, outBytes = 0, reconnects = 0;
    s = natsStatistics_GetCounts(stats, &inMsgs, &inBytes, &outMsgs, &outBytes, &reconnects);
    natsStatistics_Destroy(stats);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get statistics counts");
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsConnectionStats, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }
    h->setKeyValue("in_msgs", (int64)inMsgs, xsink);
    if (!*xsink) {
        h->setKeyValue("in_bytes", (int64)inBytes, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("out_msgs", (int64)outMsgs, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("out_bytes", (int64)outBytes, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("reconnects", (int64)reconnects, xsink);
    }
    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

namespace {
//! Frees a server list of the C client
class NatsServerListHolder {
public:
    char** servers = nullptr;
    int count = 0;

    DLLLOCAL ~NatsServerListHolder() {
        if (servers) {
            for (int i = 0; i < count; ++i) {
                free(servers[i]);
            }
            free(servers);
        }
    }
};
}

std::string QoreNatsConnection::getSafeConnectedUrl(const char* full) {
    std::string url(full);
    std::string scheme = "nats";
    std::string rest = url;
    size_t pos = url.find("://");
    if (pos != std::string::npos) {
        scheme = url.substr(0, pos);
        rest = url.substr(pos + 3);
    }
    // a scheme with characters that a scheme cannot have (such as user information) is not given
    bool valid = !scheme.empty() && isalpha((unsigned char)scheme[0]);
    for (char ch : scheme) {
        if (!isalnum((unsigned char)ch) && ch != '+' && ch != '-' && ch != '.') {
            valid = false;
            break;
        }
    }
    if (!valid) {
        scheme = "<masked>";
    }

    // the host and port of the server, from the server list: the one that ends the URL (or precedes its path),
    // preferring one after an '@' or at the start, then the longest
    std::string hostport;
    {
        NatsServerListHolder list;
        if (natsConnection_GetServers(conn, &list.servers, &list.count) == NATS_OK && list.servers) {
            int best = 0;
            for (int i = 0; i < list.count; ++i) {
                const char* sep = strstr(list.servers[i], "://");
                std::string key = sep ? std::string(sep + 3) : std::string(list.servers[i]);
                if (key.empty()) {
                    continue;
                }
                for (size_t p = rest.find(key); p != std::string::npos; p = rest.find(key, p + 1)) {
                    size_t end = p + key.size();
                    if (end != rest.size() && rest[end] != '/') {
                        continue;
                    }
                    int score = (!p || rest[p - 1] == '@') ? 2 : 1;
                    if (score > best || (score == best && key.size() > hostport.size())) {
                        best = score;
                        hostport = key;
                    }
                }
            }
        }
    }
    if (hostport.empty()) {
        // the host cannot be told from the user information
        return scheme + "://<masked>";
    }
    return scheme + "://" + (has_userinfo ? "<masked>@" : "") + hostport;
}

//! Converts a server list of the C client, which gives every server the nats scheme, to a Qore list
/** @param tls true if the module required TLS: the servers are then given the tls scheme; a connection whose server
    required TLS without the module requiring it keeps the nats scheme
*/
static QoreListNode* nats_server_list_to_qore(char** servers, int count, bool tls, ExceptionSink* xsink) {
    ReferenceHolder<QoreListNode> list(new QoreListNode(stringTypeInfo), xsink);
    for (int i = 0; i < count; ++i) {
        const char* srv = servers[i];
        if (tls && !strncmp(srv, "nats://", 7)) {
            QoreStringNode* str = new QoreStringNode("tls://");
            str->concat(srv + 7);
            list->push(str, xsink);
        } else {
            list->push(new QoreStringNode(srv), xsink);
        }
        free(servers[i]);
        if (*xsink) {
            // Free remaining strings
            for (int j = i + 1; j < count; ++j) {
                free(servers[j]);
            }
            free(servers);
            return nullptr;
        }
    }
    free(servers);
    return list.release();
}

QoreListNode* QoreNatsConnection::getServers(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }
    char** servers = nullptr;
    int count = 0;
    natsStatus s = natsConnection_GetServers(conn, &servers, &count);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get servers");
        return nullptr;
    }
    if (!servers || count == 0) {
        if (servers) {
            free(servers);
        }
        return new QoreListNode(stringTypeInfo);
    }
    return nats_server_list_to_qore(servers, count, module_tls, xsink);
}

QoreListNode* QoreNatsConnection::getDiscoveredServers(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }
    char** servers = nullptr;
    int count = 0;
    natsStatus s = natsConnection_GetDiscoveredServers(conn, &servers, &count);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to get discovered servers");
        return nullptr;
    }
    if (!servers || count == 0) {
        if (servers) {
            free(servers);
        }
        return new QoreListNode(stringTypeInfo);
    }
    return nats_server_list_to_qore(servers, count, module_tls, xsink);
}

int QoreNatsConnection::reconnect(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }
    natsStatus s = natsConnection_Reconnect(conn);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-CONNECTION-ERROR", s, "failed to reconnect");
        return -1;
    }
    return 0;
}

QoreHashNode* QoreNatsConnection::getConnectionInfo(ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-CONNECTION-ERROR", "not connected");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsConnectionInfo, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }

    // connected_url
    char url_buf[512];
    if (natsConnection_GetConnectedUrl(conn, url_buf, sizeof(url_buf)) == NATS_OK) {
        // the C client returns the URL with the user information that it was given
        h->setKeyValue("connected_url", new QoreStringNode(getSafeConnectedUrl(url_buf)), xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    // server_id
    char id_buf[256];
    if (natsConnection_GetConnectedServerId(conn, id_buf, sizeof(id_buf)) == NATS_OK) {
        h->setKeyValue("server_id", new QoreStringNode(id_buf), xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    // client_id
    uint64_t cid = 0;
    if (natsConnection_GetClientID(conn, &cid) == NATS_OK) {
        h->setKeyValue("client_id", (int64)cid, xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    // client_ip
    {
        char* ip = nullptr;
        if (natsConnection_GetClientIP(conn, &ip) == NATS_OK && ip) {
            h->setKeyValue("client_ip", new QoreStringNode(ip), xsink);
            free(ip);
            if (*xsink) {
                return nullptr;
            }
        }
    }

    // rtt_ms
    {
        int64_t rtt_ns = 0;
        if (natsConnection_GetRTT(conn, &rtt_ns) == NATS_OK) {
            h->setKeyValue("rtt_ms", (int64)(rtt_ns / 1000000LL), xsink);
            if (*xsink) {
                return nullptr;
            }
        }
    }

    // max_payload
    if (!*xsink) {
        h->setKeyValue("max_payload", (int64)natsConnection_GetMaxPayload(conn), xsink);
    }

    // has_header_support
    if (!*xsink) {
        h->setKeyValue("has_header_support",
            natsConnection_HasHeaderSupport(conn) == NATS_OK, xsink);
    }

    // local_ip + local_port
    {
        char* lip = nullptr;
        int lport = 0;
        if (natsConnection_GetLocalIPAndPort(conn, &lip, &lport) == NATS_OK) {
            if (lip) {
                h->setKeyValue("local_ip", new QoreStringNode(lip), xsink);
                free(lip);
                if (*xsink) {
                    return nullptr;
                }
            }
            if (!*xsink) {
                h->setKeyValue("local_port", (int64)lport, xsink);
            }
        }
    }

    // is_reconnecting
    if (!*xsink) {
        h->setKeyValue("is_reconnecting", natsConnection_IsReconnecting(conn), xsink);
    }

    // is_draining
    if (!*xsink) {
        h->setKeyValue("is_draining", natsConnection_IsDraining(conn), xsink);
    }

    // buffered
    if (!*xsink) {
        h->setKeyValue("buffered", (int64)natsConnection_Buffered(conn), xsink);
    }

    if (*xsink) {
        return nullptr;
    }

    // servers
    {
        char** srvs = nullptr;
        int cnt = 0;
        if (natsConnection_GetServers(conn, &srvs, &cnt) == NATS_OK && srvs) {
            if (cnt > 0) {
                QoreListNode* srv_list = nats_server_list_to_qore(srvs, cnt, module_tls, xsink);
                if (*xsink) {
                    return nullptr;
                }
                h->setKeyValue("servers", srv_list, xsink);
                if (*xsink) {
                    return nullptr;
                }
            } else {
                free(srvs);
            }
        }
    }

    // discovered_servers
    {
        char** dsrvs = nullptr;
        int dcnt = 0;
        if (natsConnection_GetDiscoveredServers(conn, &dsrvs, &dcnt) == NATS_OK && dsrvs) {
            if (dcnt > 0) {
                QoreListNode* dsrv_list = nats_server_list_to_qore(dsrvs, dcnt, module_tls, xsink);
                if (*xsink) {
                    return nullptr;
                }
                h->setKeyValue("discovered_servers", dsrv_list, xsink);
                if (*xsink) {
                    return nullptr;
                }
            } else {
                free(dsrvs);
            }
        }
    }

    // stats
    {
        QoreHashNode* stats = getStats(xsink);
        if (*xsink) {
            return nullptr;
        }
        h->setKeyValue("stats", stats, xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    return h.release();
}

QoreNatsMicroService* QoreNatsConnection::createMicroService(const QoreHashNode* config,
        QoreProgram* pgm, ExceptionSink* xsink) {
    if (!conn) {
        xsink->raiseException("NATS-MICRO-ERROR", "not connected");
        return nullptr;
    }
    QoreNatsMicroService* svc = new QoreNatsMicroService(conn, services, config, pgm, xsink);
    if (*xsink) {
        // a service that failed to be created is not used
        svc->deref();
        return nullptr;
    }
    return svc;
}
