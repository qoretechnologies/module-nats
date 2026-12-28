# -*- mode: qore; indent-tabs-mode: nil -*-
#! @file NatsHelper.qc NATS helper utilities

/*  NatsHelper.qc Copyright 2026 Qore Technologies, s.r.o.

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

#! Contains all public definitions in the NatsUtil module
public namespace Nats {

#! Parsed NATS URL components; see @ref Nats::NatsHelper::parseUrl() "NatsHelper::parseUrl()"
public hashdecl NatsUrlInfo {
    #! URL scheme in lower case (ex: \c "nats", \c "tls" or \c "natss"); \c "nats" if the URL has none
    string scheme = "nats";
    #! Server hostname (an IPv6 address without its brackets)
    string host = "localhost";
    #! Server port
    int port = 4222;
    #! Optional username for authentication
    *string username;
    #! Optional password for authentication
    *string password;
    #! True if the URL has user information (a user name, a password or a token), also an empty one
    /** @since NatsUtil 1.1
    */
    bool has_userinfo = False;
}

#! NATS helper utility class
/** Provides static methods for subject validation and URL parsing.

    @since NatsUtil 1.0
*/
public class NatsHelper {
    #! Validates a NATS subject
    /** @param subject the subject to validate
        @return True if the subject is valid

        A valid subject:
        - Is not empty
        - Does not contain spaces
        - Tokens (separated by '.') are not empty
        - Wildcards '*' and '>' are valid only as complete tokens
        - '>' is only valid as the last token
    */
    static bool isValidSubject(string subject) {
        if (!subject.val()) {
            return False;
        }
        if (subject =~ /\s/) {
            return False;
        }
        list<string> tokens = subject.split(".");
        for (int i = 0; i < tokens.size(); ++i) {
            string tok = tokens[i];
            if (!tok.val()) {
                return False;
            }
            if (tok == ">") {
                # '>' must be the last token
                if (i != tokens.size() - 1) {
                    return False;
                }
            } else if (tok == "*") {
                # '*' is valid as a complete token
            } else if (tok =~ /[*>]/) {
                # '*' or '>' embedded in other characters is invalid
                return False;
            }
        }
        return True;
    }

    #! Parses a NATS URL into components as the C client parses it
    /** @param url the NATS URL: one server, as the C client takes the \c url option and each server of the
        \c servers option (a comma does not separate servers there)
        @return a hash<NatsUrlInfo> with parsed URL components

        White space around the URL is ignored, the scheme ends at the first \c "://", the user information ends at
        the last \c "@" (the user name ends at its first \c ":"), and the port follows the last \c ":" after the end
        of an IPv6 address; the binary module parses URLs with the same rule (since NatsUtil 1.1)
    */
    static hash<NatsUrlInfo> parseUrl(string url) {
        hash<NatsUrlInfo> rv();
        string rest = NatsHelper::trimUrl(url);
        int pos = rest.find("://");
        if (pos != -1) {
            rv.scheme = rest.substr(0, pos).lwr();
            if (rv.scheme.find("@") != -1) {
                # user information before the scheme separator
                rv.has_userinfo = True;
            }
            rest = rest.substr(pos + 3);
        }
        int at = rest.rfind("@");
        if (at != -1) {
            rv.has_userinfo = True;
            string userinfo = rest.substr(0, at);
            int sep = userinfo.find(":");
            if (sep == -1) {
                rv.username = userinfo;
            } else {
                if (sep) {
                    rv.username = userinfo.substr(0, sep);
                }
                if (sep + 1 < userinfo.length()) {
                    rv.password = userinfo.substr(sep + 1);
                }
            }
            rest = rest.substr(at + 1);
        }
        int rb = rest.rfind("]");
        int colon = rest.rfind(":");
        if (colon != -1 && colon > rb) {
            string port = rest.substr(colon + 1);
            rest = rest.substr(0, colon);
            int slash = port.find("/");
            if (slash != -1) {
                port = port.substr(0, slash);
            }
            if (port.val()) {
                rv.port = port.toInt();
            }
        }
        if (rest.length() > 1 && rest.substr(0, 1) == "[" && rest.substr(-1) == "]") {
            rest = rest.substr(1, rest.length() - 2);
        }
        if (rest.val()) {
            rv.host = rest;
        }
        return rv;
    }

    #! Returns the client options for a connection to the given URL with the given authentication and TLS options
    /** A URL with the \c natss or \c tls scheme requires TLS: the client options make the connection fail if the
        server does not support TLS or if the TLS handshake fails, and nothing, such as a credential, is sent to the
        server before the TLS session is established; the URL in the client options has the \c tls scheme.

        The certificate of the server is verified as by the other TLS connections of %Qore: if \c ssl_verify_cert is
        @ref True "True", the certificate chain and the host name of the server are verified; if it is
        @ref False "False", the server is not verified; if it is not set, the process-wide TLS verification mode
        applies (see @ref Qore::set_global_tls_verify_mode() "set_global_tls_verify_mode()"), which verifies the
        server by default.  The certificate chain is verified with the CA certificates of \c ssl_ca_file if it is set,
        otherwise with the default CA certificates of the system (which honor the \c SSL_CERT_FILE and
        \c SSL_CERT_DIR environment variables).

        @param url the URL of the server: \c nats://host[:port], \c natss://host[:port], \c tls://host[:port] or
        \c host[:port]
        @param opts the options:
        - \c token: the authentication token
        - \c username: the user name for authentication
        - \c password: the password for authentication
        - \c max_message_size: maximum size in bytes of a single received message payload (\c 0, the default, means
          no limit); note that \c nats.c does not offer a wire-level limit on a single incoming message before
          buffering it in the C client, so this limit is enforced when messages are delivered from \c nats.c
        - \c max_pending_msgs: maximum number of pending inbound messages buffered per subscription by \c nats.c
          (\c 0, the default, uses the \c nats.c default of 65536)
        - \c max_pending_bytes: maximum number of pending inbound bytes buffered per subscription by \c nats.c
          (\c 0, the default, uses the \c nats.c default of 64 MiB)
        - \c ssl_ca_file: the path to a file with the CA certificates in PEM format that verify the server's
          certificate
        - \c ssl_cert_path: the path to the X.509 client certificate file in PEM format for mutual TLS; requires
          \c ssl_key_path
        - \c ssl_key_path: the path to the private key file in PEM format of the client certificate; requires
          \c ssl_cert_path
        - \c ssl_verify_cert: @ref True "True": verify the server; @ref False "False": do not verify the server;
          not set: the process-wide TLS verification mode applies

        @return the client options for @ref Qore::Nats::NatsConnection::constructor(hash<NatsConnectionOptions>)
        "NatsConnection::constructor()"

        @throw NATS-OPTION-ERROR a TLS option was given with a URL that does not require TLS; \c ssl_verify_cert is
        not a boolean value; only one of \c ssl_cert_path and \c ssl_key_path was given

        @since NatsUtil 1.1
    */
    static hash<NatsConnectionOptions> getConnectionOptions(string url, *hash<auto> opts) {
        hash<NatsUrlInfo> info = NatsHelper::parseUrl(url);
        bool tls = NatsHelper::requiresTls(url);
        if (tls) {
            # the URL in the client options has the "tls" scheme
            string str = NatsHelper::trimUrl(url);
            url = "tls://" + str.substr(str.find("://") + 3);
        }

        hash<NatsConnectionOptions> rv(<NatsConnectionOptions>{
            "url": url,
        });
        if (opts.token) {
            rv.token = opts.token;
        }
        if (opts.username) {
            rv.username = opts.username;
        }
        if (opts.password) {
            rv.password = opts.password;
        }
        foreach string limit_opt in (("max_message_size", "max_pending_msgs", "max_pending_bytes")) {
            if (exists opts{limit_opt}) {
                if (opts{limit_opt}.typeCode() != NT_INT) {
                    throw "NATS-OPTION-ERROR", sprintf("the %y option must be an integer; got type %y",
                        limit_opt, opts{limit_opt}.type());
                }
                int val = opts{limit_opt};
                if (val < 0) {
                    throw "NATS-OPTION-ERROR", sprintf("the %y option must not be negative; got %d",
                        limit_opt, val);
                }
                if (limit_opt == "max_pending_msgs" && val > 0x7fffffff) {
                    throw "NATS-OPTION-ERROR", sprintf("the %y option must not exceed 2147483647; got %d",
                        limit_opt, val);
                }
                if (val > 0) {
                    rv{limit_opt} = val;
                }
            }
        }

        if (!tls) {
            foreach string key in (TlsOptionKeys) {
                if (exists opts{key}) {
                    throw "NATS-OPTION-ERROR", sprintf("option %y requires TLS, but URL %y does not use TLS (use "
                        "the \"natss\" or \"tls\" scheme)", key, NatsHelper::getSafeUrl(url));
                }
            }
            return rv;
        }

        hash<NatsTlsOptions> tls_opts();
        if (opts.ssl_ca_file) {
            tls_opts.ca_cert = opts.ssl_ca_file;
        }
        if ((exists opts.ssl_cert_path) != (exists opts.ssl_key_path)) {
            throw "NATS-OPTION-ERROR", "the \"ssl_cert_path\" and \"ssl_key_path\" options must be given together";
        }
        if (opts.ssl_cert_path) {
            tls_opts.client_cert = opts.ssl_cert_path;
            tls_opts.client_key = opts.ssl_key_path;
        }
        if (NatsHelper::verifyServer(opts.ssl_verify_cert)) {
            # a client library that does not verify the host name of each server verifies only the expected host
            # name, the same for every server; one that does verifies each server, also one that the cluster
            # reports, for its own host
            if (!NATS_FORCED_HOST_VERIFICATION) {
                tls_opts.expected_hostname = info.host;
            }
        } else {
            tls_opts.skip_verify = True;
        }
        rv.tls = tls_opts;
        return rv;
    }

    #! Returns True if the server's certificate must be verified
    /** @param ssl_verify_cert the \c ssl_verify_cert option: @ref True "True" or @ref False "False" sets the
        verification explicitly; if not set, the process-wide TLS verification mode applies

        @throw NATS-OPTION-ERROR \a ssl_verify_cert is not a boolean value
    */
    private static bool verifyServer(auto ssl_verify_cert) {
        if (exists ssl_verify_cert) {
            if (ssl_verify_cert.typeCode() != NT_BOOLEAN) {
                throw "NATS-OPTION-ERROR", sprintf("the \"ssl_verify_cert\" option must be a boolean value; got "
                    "type %y", ssl_verify_cert.type());
            }
            return ssl_verify_cert;
        }
%ifdef HAVE_GLOBAL_TLS_VERIFY_MODE
        return get_global_tls_verify_mode() == TlsVerifyMode::Strict;
%else
        # without a process-wide TLS verification mode, the server is verified
        return True;
%endif
    }

    #! Returns the URL with its user information masked
    /** The user information (a user name, a password or a token: everything before the last \c "@", as the C client
        parses it, also an empty user name or one with a comma) is replaced with \c "<masked>"; the scheme, host and
        port are kept, as in the error messages of the binary module.  A URL is one server, as the C client takes it:
        a comma does not separate servers.

        @since NatsUtil 1.1
    */
    static string getSafeUrl(string url) {
        string str = NatsHelper::trimUrl(url);
        int at = str.rfind("@");
        if (at == -1) {
            return str;
        }
        int pos = str.find("://");
        if (pos != -1 && str.find("@") > pos) {
            return str.substr(0, pos + 3) + "<masked>@" + str.substr(at + 1);
        }
        # no scheme, or user information before the scheme separator
        return "<masked>@" + str.substr(at + 1);
    }

    #! Returns True if the NATS URL has the \c tls or \c natss scheme, in any case (see @ref parseUrl())
    /** The binary module uses the same rule to require TLS for a URL

        @since NatsUtil 1.1
    */
    static bool requiresTls(string url) {
        string scheme = NatsHelper::parseUrl(url).scheme;
        return scheme == "tls" || scheme == "natss";
    }

    #! Returns the URL without the white space around it, as the C client trims it
    private static string trimUrl(string url) {
        return regex_subst(url, "^\\s+|\\s+$", "", RE_Global);
    }

    public {
        #! The options that configure TLS in @ref getConnectionOptions()
        const TlsOptionKeys = ("ssl_ca_file", "ssl_cert_path", "ssl_key_path", "ssl_verify_cert");
    }
}

} # namespace Nats
