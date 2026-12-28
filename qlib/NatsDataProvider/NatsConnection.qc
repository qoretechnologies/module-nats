# -*- mode: qore; indent-tabs-mode: nil -*-
#! @file NatsConnection.qc NATS connection provider

/*  NatsConnection.qc Copyright 2026 Qore Technologies, s.r.o.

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

#! Connection class for plain NATS connections (nats://)
/** supports the options from @ref NatsDataProvider::ConstructorOptions

    @since NatsDataProvider 1.0
*/
public class NatsConnectionProvider inherits ConnectionProvider::AbstractConnectionWithInfo {
    #! Returns the functional domains of the connection's clients (qoretechnologies/qore#7097)
    /** The clients connect to a NATS server, also those of NatsTlsConnectionProvider
    */
    private final int getConnectionDomainsImpl() {
        return DOM_NETWORK;
    }

    public {
        #! Connection scheme info
        const ConnectionScheme = ConnectionProvider::connection_scheme_presentation("NatsDataProvider",
            "NatsConnectionProvider", "en", <ConnectionSchemeInfo>{
            "display_name": "NATS Connection",
            "short_desc": "A connection to a NATS server",
            "desc": "A connection to a NATS messaging server for publish/subscribe, "
                "request/reply, and queue group messaging patterns.\n\n"
                "Supports plaintext (`nats://`) connections with optional token or "
                "username/password authentication.",
            "cls": Class::forName("NatsDataProvider::NatsConnectionProvider"),
            "schemes": {
                "nats": True,
            },
            "base_scheme_map": {
                "nats": "nats",
            },
            "options": {
                "token": <ConnectionOptionInfo>{
                    "display_name": "Token",
                    "short_desc": "Authentication token",
                    "type": "string",
                    "desc": "Token for NATS token-based authentication.\n\n"
                        "Mutually exclusive with `username`/`password` authentication.",
                    "sensitive": True,
                },
                "username": <ConnectionOptionInfo>{
                    "display_name": "Username",
                    "short_desc": "Username for authentication",
                    "type": "string",
                    "desc": "Username for NATS username/password authentication.\n\n"
                        "Must be used together with `password`.",
                },
                "password": <ConnectionOptionInfo>{
                    "display_name": "Password",
                    "short_desc": "Password for authentication",
                    "type": "string",
                    "desc": "Password for NATS username/password authentication.\n\n"
                        "Must be used together with `username`.",
                    "sensitive": True,
                },
                "max_message_size": <ConnectionOptionInfo>{
                    "display_name": "Maximum message size",
                    "short_desc": "Maximum size in bytes of a single received message payload",
                    "type": "int",
                    "desc": "Maximum size in bytes of a single received message payload or Key-Value entry value; "
                        "`0` (default) means no limit.\n\n"
                        "**Note:** `nats.c` does not offer a wire-level limit on a single incoming message before "
                        "buffering it in the C client; this limit is enforced when messages or KV entries are "
                        "delivered from `nats.c` (raising `NATS-MESSAGE-TOO-LARGE` without copying the payload "
                        "into Qore). Messages are settled only for JetStream subscriptions: on explicit-ack "
                        "consumers, oversized messages are settled with `natsMsg_Term()` so the server does not "
                        "redeliver them (on streams with work-queue or interest retention, terminating a message "
                        "can remove it from the stream permanently); on `NATS_ACK_ALL` consumers, oversized "
                        "messages are not terminated so earlier unacknowledged messages are not acknowledged "
                        "implicitly; if consumer settings cannot be retrieved, oversized messages are not settled "
                        "and will be redelivered until the consumer's delivery limit. Use `max_pending_bytes` and "
                        "`max_pending_msgs` to bound `nats.c`'s per-subscription receive buffer.",
                    "default_value": 0,
                },
                "max_pending_msgs": <ConnectionOptionInfo>{
                    "display_name": "Maximum pending messages",
                    "short_desc": "Maximum pending inbound messages per subscription",
                    "type": "int",
                    "desc": "Maximum number of inbound messages buffered per subscription by `nats.c` before "
                        "slow-consumer drops begin; `0` (default) uses `nats.c`'s default (`65536`).",
                    "default_value": 0,
                },
                "max_pending_bytes": <ConnectionOptionInfo>{
                    "display_name": "Maximum pending bytes",
                    "short_desc": "Maximum pending inbound bytes per subscription",
                    "type": "int",
                    "desc": "Maximum number of inbound bytes buffered per subscription by `nats.c` before "
                        "slow-consumer drops begin; `0` (default) uses `nats.c`'s default (`64 MiB`).",
                    "default_value": 0,
                },
            },
        });
    }

    #! Creates the NatsConnectionProvider object
    constructor(string name, string desc, string url, hash<auto> attr = {},
            hash<auto> options = {}, *LoggerInterface logger)
            : AbstractConnectionWithInfo(name, desc, url, attr, options, logger) {
        checkSizeOptions();
    }

    #! Creates the NatsConnectionProvider object from a config hash
    /** @param config with the following keys:
        - name (required string): the connection name
        - display_name (optional string): the display name
        - short_desc (optional string): a short description in plain text
        - desc (optional string): a long description with markdown formatting
        - url (required string): the connection URL
        - opts (optional hash): connection options
        - logger (optional LoggerInterface object): logger for the connection
        @param attr optional connection attributes
        - monitor (optional bool): should the connection be monitored? Default: True
        - enabled (optional bool): is the connection enabled? Default: True
        - locked (optional bool): is the connection locked? Default: False
        - debug_data (optional bool): debug data? Default: False
        - tags (optional hash): tags for the connection; no default value

        @throw CONNECTION-OPTION-ERROR missing or invalid connection option or attribute
    */
    constructor(hash<auto> config, *hash<auto> attr) : AbstractConnectionWithInfo(config, attr) {
        checkSizeOptions();
    }

    #! Validates non-negative size/pending limit connection options
    private checkSizeOptions() {
        foreach string opt in (("max_message_size", "max_pending_msgs", "max_pending_bytes")) {
            if (exists opts{opt} && opts{opt} < 0) {
                throw "CONNECTION-OPTION-ERROR", sprintf("connection %y: %s option must not be negative; got %d",
                    name, opt, opts{opt});
            }
        }
        if (exists opts.max_pending_msgs && opts.max_pending_msgs > 0x7fffffff) {
            throw "CONNECTION-OPTION-ERROR", sprintf("connection %y: max_pending_msgs option must not exceed "
                "2147483647; got %d", name, opts.max_pending_msgs);
        }
    }

    #! Returns the string type name for the connection object
    string getType() {
        return "nats";
    }

    #! Returns information about the connection
    /** Without the \c with_passwords option, no part of the user information of the URL is shown, as in its safe
        URL: it is masked in \c url (see getSafeUrl(hash)), the user name is removed from \c url_hash (the base
        class removes the password; a user name alone is a token), and the \c protocol of \c url_hash is masked if it
        holds user information (given before the scheme separator); getInfoAsData(), getExtendedInfo() and
        getExtendedInfoAsData() give the same

        @since NatsDataProvider 1.1
    */
    hash<ConnectionInfo> getInfo(*hash<auto> opts) {
        hash<ConnectionInfo> h = AbstractConnectionWithInfo::getInfo(opts);
        if (!opts.with_passwords) {
            # the user name alone is a token, and the user information is masked whole in the safe URL
            delete h.url_hash.username;
            if (h.url_hash.protocol =~ /@/) {
                # user information before the scheme separator
                h.url_hash.protocol = "<masked>";
            }
        }
        return h;
    }

    #! Parses the URL of the connection
    /** An error is raised with the URL with its user information masked (see getSafeUrl(hash)), and without the
        original message if it shows the user information

        @throw PARSE-URL-ERROR the URL cannot be parsed

        @since NatsDataProvider 1.1
    */
    private hash<auto> parseUrl(string url) {
        try {
            return AbstractConnectionWithInfo::parseUrl(url);
        } catch (hash<ExceptionInfo> ex) {
            string safe = NatsHelper::getSafeUrl(url);
            string desc = replace(ex.desc, url, safe);
            if (NatsConnectionProvider::showsUserInfo(desc, url)) {
                desc = "the URL cannot be parsed";
            }
            throw ex.err, desc.find(safe) != -1 ? desc : sprintf("%s (URL: %s)", desc, safe);
        }
    }

    #! Returns True if the text shows any part of the user information of the URL, in any case
    /** The user information is what precedes the last \c "@" (after the scheme separator if the \c "@" follows it),
        and its parts are separated by \c ":" and \c "@"; a short part can match other text, which then makes the
        message less specific, never less safe
    */
    private static bool showsUserInfo(string text, string url) {
        string str = trim(url);
        int at = str.rfind("@");
        if (at == -1) {
            return False;
        }
        int pos = str.find("://");
        string userinfo = (pos != -1 && str.find("@") > pos) ? str.substr(pos + 3, at - pos - 3) : str.substr(0, at);
        string lwr = text.lwr();
        foreach string part in (userinfo.split(":")) {
            foreach string piece in (part.split("@")) {
                if (piece.val() && lwr.find(piece.lwr()) != -1) {
                    return True;
                }
            }
        }
        return False;
    }

    #! Returns the safe URL of the connection, with its user information masked
    /** The base class makes the \c safe_url member with this method, which getSafeUrl(), the \c url of the
        information, the ping results and the errors of the connection show; the user information of a NATS URL is
        masked whole, as a user name alone, as in \c nats://TOKEN@host, is a token for the NATS client

        @see @ref Nats::NatsHelper::getSafeUrl() "NatsHelper::getSafeUrl()"

        @since NatsDataProvider 1.1
    */
    private string getSafeUrl(hash<auto> urlh) {
        return NatsHelper::getSafeUrl(url);
    }

    #! Returns @ref True, as this connection class returns a data provider with the @ref getDataProvider() method
    bool hasDataProvider() {
        return True;
    }

    #! Returns the data provider application name this connection serves
    *string getAppName() {
        return NatsDataProvider::AppName;
    }

    #! Returns a NatsDataProvider for this connection
    /** The data provider connects with the connection's URL and options, so a \c natss connection gives a data
        provider that requires TLS and verifies the server in the same way
    */
    AbstractDataProvider getDataProvider(*hash<auto> constructor_options) {
        return new NatsDataProvider(opts + {"url": url} + constructor_options);
    }

    #! Returns the ConnectionSchemeInfo
    private hash<ConnectionSchemeInfo> getConnectionSchemeInfoImpl() {
        return ConnectionScheme;
    }

    #! Returns a hash of data provider constructor option info, if applicable
    private *hash<string, hash<DataProviderOptionInfo>> getDataProviderConstructorOptionsImpl() {
        return NatsDataProvider::ConstructorOptions;
    }

    #! Override to set child data provider capabilities once per child class
    private setChildCapabilities() {
        children_can_support_apis = True;
        children_can_support_observers = True;
    }

    #! Returns the client options of the connection: the URL, the authentication options and the TLS options
    /** The process-wide TLS verification mode is read here, when the client connects

        @see @ref Nats::NatsHelper::getConnectionOptions() "NatsHelper::getConnectionOptions()"
    */
    private hash<NatsConnectionOptions> getNatsConnectionOptions() {
        return NatsHelper::getConnectionOptions(url, opts);
    }

    #! Returns the underlying connection object
    private Qore::Nats::NatsConnection getImpl(bool connect = True, *hash<auto> rtopts) {
        return new Qore::Nats::NatsConnection(getNatsConnectionOptions());
    }

    #! Pings the server: connects a client and closes it
    /** @throw NATS-CONNECTION-ERROR the client cannot connect; the error is the result of the ping (see
        @ref ConnectionProvider::AbstractConnection::ping() "AbstractConnection::ping()")
    */
    private pingImpl() {
        Qore::Nats::NatsConnection conn(getNatsConnectionOptions());
        conn.close();
    }
}

#! Connection class for TLS NATS connections (natss://)
/** A \c natss connection requires TLS: it fails if the server does not support TLS or if the TLS handshake fails,
    and it sends nothing, such as a credential, to the server before the TLS session is established.

    The \c ssl_verify_cert connection option sets the verification of the server: @ref True "True": the certificate
    chain and the host name of the server are verified; @ref False "False": the server is not verified; if it is not
    set, the process-wide TLS verification mode applies (see
    @ref Qore::set_global_tls_verify_mode() "set_global_tls_verify_mode()"), which verifies the server by default.
    The certificate chain is verified with the CA certificates in the \c ssl_ca_file option if it is set, otherwise
    with the system's default CA certificates (which honor the \c SSL_CERT_FILE and \c SSL_CERT_DIR environment
    variables).  The \c ssl_cert_path and \c ssl_key_path options give a client certificate for mutual TLS.

    Supports the options from @ref NatsDataProvider::ConstructorOptions

    @see @ref natsdataprovider_tls

    @since NatsDataProvider 1.0
*/
public class NatsTlsConnectionProvider inherits NatsConnectionProvider {
    public {
        #! Connection scheme info for TLS
        const ConnectionScheme = ConnectionProvider::connection_scheme_presentation("NatsDataProvider",
            "NatsTlsConnectionProvider", "en", <ConnectionSchemeInfo>{
            "display_name": "NATS TLS Connection",
            "short_desc": "A TLS-encrypted connection to a NATS server",
            "desc": "A TLS-encrypted connection to a NATS messaging server.\n\n"
                "Provides the same messaging capabilities as the plaintext connection "
                "with transport-layer encryption for secure communication.\n\n"
                "The connection fails if TLS cannot be established, and nothing is sent to the "
                "server before the TLS session is established. The server's certificate is "
                "verified unless verification is turned off.",
            "cls": Class::forName("NatsDataProvider::NatsTlsConnectionProvider"),
            "schemes": {
                "natss": True,
            },
            "base_scheme_map": {
                "tls": "natss",
            },
            "options": NatsConnectionProvider::ConnectionScheme.options + TlsOptions,
        });

        #! The TLS options of the connection
        const TlsOptions = {
            "ssl_ca_file": <ConnectionOptionInfo>{
                "display_name": "SSL CA file",
                "short_desc": "The CA certificates that verify the server",
                "type": "string",
                "desc": "The path to a file with the CA certificates in PEM format that verify the server's "
                    "certificate; if not set, the system's default CA certificates are used",
                "subst_env_vars": True,
            },
            "ssl_cert_path": <ConnectionOptionInfo>{
                "display_name": "SSL certificate location",
                "short_desc": "The location of the X.509 client certificate to use",
                "type": "string",
                "desc": "The path to an X.509 client certificate file in PEM format for mutual TLS; must be used "
                    "together with `ssl_key_path`",
                "subst_env_vars": True,
            },
            "ssl_key_path": <ConnectionOptionInfo>{
                "display_name": "SSL key location",
                "short_desc": "The location of the private key file",
                "type": "string",
                "desc": "The path to the private key file in PEM format for the X.509 client certificate; must be "
                    "used together with `ssl_cert_path`",
                "subst_env_vars": True,
            },
            # no default value: without it, the process-wide TLS verification mode applies
            "ssl_verify_cert": <ConnectionOptionInfo>{
                "display_name": "SSL verify certificate",
                "short_desc": "If true then server certificates will be verified",
                "type": "bool",
                "desc": "If `True`, the certificate chain and the host name of the server are verified; if "
                    "`False`, the server is not verified; if not set, the process-wide TLS verification mode "
                    "applies, which verifies the server by default",
            },
        };
    }

    #! Creates the NatsTlsConnectionProvider object
    constructor(string name, string desc, string url, hash<auto> attr = {},
            hash<auto> options = {}, *LoggerInterface logger)
            : NatsConnectionProvider(name, desc, url, attr, options, logger) {
    }

    #! Creates the NatsTlsConnectionProvider object from a config hash
    constructor(hash<auto> config, *hash<auto> attr) : NatsConnectionProvider(config, attr) {
    }

    #! Returns the string type name for the connection object
    string getType() {
        return "natss";
    }

    private hash<ConnectionSchemeInfo> getConnectionSchemeInfoImpl() {
        return ConnectionScheme;
    }
}

} # namespace NatsDataProvider
