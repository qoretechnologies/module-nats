# -*- mode: qore; indent-tabs-mode: nil -*-
#! @file NatsJetStreamDataProvider.qc Main NATS JetStream data provider

/*  NatsJetStreamDataProvider.qc Copyright 2026 Qore Technologies, s.r.o.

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

#! Contains all public definitions in the NatsJetStreamDataProvider module
public namespace NatsJetStreamDataProvider {

#! Main NATS JetStream data provider
/** Root data provider for NATS JetStream. Children are:
    - \c streams — stream management (create, delete, info, list, names, purge, update)
    - \c consumers — consumer management (create, delete, info, list, names, pause, update)
    - \c messages — direct message access (get, get-last, delete, erase)
    - \c publish — publish with JetStream acknowledgment
    - \c subscribe — push-based JetStream subscription
    - \c pull-subscribe — pull-based JetStream subscription
    - \c kv — key-value store operations (put, get, delete, keys, history, create-bucket,
      delete-bucket, status)
    - \c account-info — account resource usage and API statistics

    @since NatsJetStreamDataProvider 1.0
*/
public class NatsJetStreamDataProvider inherits AbstractDataProvider {
    public {
        #! Provider info
        const ProviderInfo = <DataProviderInfo>{
            "type": "NatsJetStreamDataProvider",
            "supports_children": True,
            "children_can_support_apis": True,
            "children_can_support_observers": True,
            "constructor_options": ConstructorOptions,
        };

        #! Constructor options
        const ConstructorOptions = {
            "url": <DataProviderOptionInfo>{
                "display_name": "URL",
                "short_desc": "NATS server URL",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "The NATS server connection URL.\n\n"
                    "Format: `nats://host:port` for plaintext, or `natss://host:port` or `tls://host:port` "
                    "for TLS. Default port is `4222`. The server must have JetStream enabled."
                    "\n\nA TLS URL requires TLS: the connection fails if TLS cannot be "
                    "established, and nothing is sent to the server before the TLS session is established.",
                "required": True,
            },
            "token": <DataProviderOptionInfo>{
                "display_name": "Token",
                "short_desc": "Authentication token",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "Token for NATS token-based authentication.\n\n"
                    "Mutually exclusive with `username`/`password` authentication.",
                "sensitive": True,
            },
            "username": <DataProviderOptionInfo>{
                "display_name": "Username",
                "short_desc": "Username for authentication",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "Username for NATS username/password authentication.\n\n"
                    "Must be used together with `password`.",
            },
            "password": <DataProviderOptionInfo>{
                "display_name": "Password",
                "short_desc": "Password for authentication",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "Password for NATS username/password authentication.\n\n"
                    "Must be used together with `username`.",
                "sensitive": True,
            },
            "max_message_size": <DataProviderOptionInfo>{
                "display_name": "Maximum message size",
                "short_desc": "Maximum size in bytes of a single received message payload",
                "type": AbstractDataProviderTypeMap."int",
                "desc": "Maximum size in bytes of a single received message payload or Key-Value entry value; `0` "
                    "(default) means no limit.\n\n"
                    "**Note:** `nats.c` does not offer a wire-level limit on a single incoming message before "
                    "buffering it in the C client; this limit is enforced when messages or KV entries are delivered "
                    "from `nats.c` (raising `NATS-MESSAGE-TOO-LARGE`). Messages are settled only for JetStream "
                    "subscriptions with explicit acknowledgement (on work-queue or interest-retention streams, "
                    "terminating a message can remove it from the stream permanently); on `NATS_ACK_ALL` consumers "
                    "or if consumer settings cannot be retrieved, oversized messages are not settled and will be "
                    "redelivered until the consumer's delivery limit.",
                "default_value": 0,
            },
            "max_pending_msgs": <DataProviderOptionInfo>{
                "display_name": "Maximum pending messages",
                "short_desc": "Maximum pending inbound messages per subscription",
                "type": AbstractDataProviderTypeMap."int",
                "desc": "Maximum number of inbound messages buffered per subscription by `nats.c`; `0` (default) "
                    "uses `nats.c`'s default (`65536`).",
                "default_value": 0,
            },
            "max_pending_bytes": <DataProviderOptionInfo>{
                "display_name": "Maximum pending bytes",
                "short_desc": "Maximum pending inbound bytes per subscription",
                "type": AbstractDataProviderTypeMap."int",
                "desc": "Maximum number of inbound bytes buffered per subscription by `nats.c`; `0` (default) "
                    "uses `nats.c`'s default (`64 MiB`).",
                "default_value": 0,
            },
            "ssl_ca_file": <DataProviderOptionInfo>{
                "display_name": "SSL CA file",
                "short_desc": "The CA certificates that verify the server",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "The path to a file with the CA certificates in PEM format that verify the server's "
                    "certificate; if not set, the system's default CA certificates are used.\n\n"
                    "Requires a TLS URL.",
            },
            "ssl_cert_path": <DataProviderOptionInfo>{
                "display_name": "SSL certificate location",
                "short_desc": "The location of the X.509 client certificate to use",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "The path to an X.509 client certificate file in PEM format for mutual TLS; must be used "
                    "together with `ssl_key_path`.\n\nRequires a TLS URL.",
            },
            "ssl_key_path": <DataProviderOptionInfo>{
                "display_name": "SSL key location",
                "short_desc": "The location of the private key file",
                "type": AbstractDataProviderTypeMap."string",
                "desc": "The path to the private key file in PEM format for the X.509 client certificate; must be "
                    "used together with `ssl_cert_path`.\n\nRequires a TLS URL.",
            },
            "ssl_verify_cert": <DataProviderOptionInfo>{
                "display_name": "SSL verify certificate",
                "short_desc": "If true then server certificates will be verified",
                "type": AbstractDataProviderTypeMap."bool",
                "desc": "If `True`, the certificate chain and the host name of the server are verified; if "
                    "`False`, the server is not verified; if not set, the process-wide TLS verification mode "
                    "applies, which verifies the server by default.\n\nRequires a TLS URL.",
            },
        };
    }

    private {
        #! The NATS client
        NatsClient client;

        #! The JetStream context
        JetStreamContext js;
    }

    #! Creates the NATS JetStream data provider
    /** @param options constructor options; a \c natss:// or \c tls:// URL requires TLS, and the \c ssl_* options set
        the CA certificates, the client certificate and the verification of the server (see
        @ref Nats::NatsHelper::getConnectionOptions() "NatsHelper::getConnectionOptions()")

        @throw CONSTRUCTOR-OPTION-ERROR invalid or missing option
        @throw NATS-OPTION-ERROR a TLS option was given with a URL that does not require TLS, or only one of
        \c ssl_cert_path and \c ssl_key_path was given
    */
    constructor(*hash<auto> options) {
        *hash<auto> checked = checkOptions("CONSTRUCTOR-OPTION-ERROR", ConstructorOptions, options);
        # a natss:// or tls:// URL requires TLS and verifies the server (see NatsHelper::getConnectionOptions())
        hash<NatsConnectionOptions> conn_opts = NatsHelper::getConnectionOptions(checked.url, checked);
        client = new NatsClient(conn_opts);
        js = client.getConnection().jetStream();
    }

    #! Returns the data provider name
    string getName() {
        return "natsjetstream";
    }

    #! Returns the data provider description
    *string getDesc() {
        return "Root data provider for NATS JetStream persistent messaging.\n\n"
            "Provides access to stream management, consumer management, guaranteed "
            "publish, push and pull subscriptions, and a distributed key-value store. "
            "JetStream extends core NATS with message persistence, at-least-once delivery, "
            "and exactly-once semantics.";
    }

    #! Returns a list of child data provider names
    private *list<string> getChildProviderNamesImpl() {
        return ("streams", "consumers", "messages", "publish", "subscribe", "pull-subscribe",
            "kv", "account-info");
    }

    #! Returns the given child data provider
    private *AbstractDataProvider getChildProviderImpl(string name) {
        switch (name) {
            case "streams":
                return new NatsJSStreamsDataProvider(js);
            case "consumers":
                return new NatsJSConsumersDataProvider(js);
            case "messages":
                return new NatsJSMessagesDataProvider(js);
            case "publish":
                return new NatsJSPublishDataProvider(js);
            case "subscribe":
                return new NatsJSSubscribeEventDataProvider(js, client);
            case "pull-subscribe":
                return new NatsJSPullSubscribeEventDataProvider(js, client);
            case "kv":
                return new NatsJSKVDataProvider(js);
            case "account-info":
                return new NatsJSAccountInfoDataProvider(js);
        }
    }

    #! Returns static provider info
    private hash<DataProviderInfo> getStaticInfoImpl() {
        return ProviderInfo;
    }
}

} # namespace NatsJetStreamDataProvider
