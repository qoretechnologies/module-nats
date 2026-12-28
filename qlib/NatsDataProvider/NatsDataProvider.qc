# -*- mode: qore; indent-tabs-mode: nil -*-
#! @file NatsDataProvider.qc Main NATS data provider

/*  NatsDataProvider.qc Copyright 2026 Qore Technologies, s.r.o.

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

#! Contains all public definitions in the NatsDataProvider module
public namespace NatsDataProvider {

#! Main NATS data provider
/** Root data provider for NATS messaging. Children are:
    - \c publish — publish messages
    - \c request — request/reply
    - \c subscribe — subscribe to messages
    - \c queue-subscribe — queue group subscription

    @since NatsDataProvider 1.0
*/
public class NatsDataProvider inherits AbstractDataProvider {
    public {
        #! Provider info
        const ProviderInfo = <DataProviderInfo>{
            "type": "NatsDataProvider",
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
                    "for TLS. Default port is `4222`.\n\nA TLS URL requires TLS: the connection fails if TLS cannot be "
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
    }

    #! Creates the NATS data provider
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
    }

    #! Returns the data provider name
    string getName() {
        return "nats";
    }

    #! Returns the data provider description
    *string getDesc() {
        return "Root data provider for NATS core messaging.\n\n"
            "Provides access to publish/subscribe, request/reply, and queue group "
            "messaging patterns over a NATS connection. For persistent messaging with "
            "streams, consumers, and key-value storage, use the JetStream data provider "
            "instead.";
    }

    #! Returns a list of child data provider names
    private *list<string> getChildProviderNamesImpl() {
        return ("publish", "request", "subscribe", "queue-subscribe");
    }

    #! Returns the given child data provider
    private *AbstractDataProvider getChildProviderImpl(string name) {
        switch (name) {
            case "publish":
                return new NatsPublishDataProvider(client);
            case "request":
                return new NatsRequestDataProvider(client);
            case "subscribe":
                return new NatsSubscribeEventDataProvider(client);
            case "queue-subscribe":
                return new NatsQueueSubscribeEventDataProvider(client);
        }
    }

    #! Returns static provider info
    private hash<DataProviderInfo> getStaticInfoImpl() {
        return ProviderInfo;
    }
}

} # namespace NatsDataProvider
