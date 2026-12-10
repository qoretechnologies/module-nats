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

#! Parsed NATS URL components
public hashdecl NatsUrlInfo {
    #! URL scheme ("nats" or "tls")
    string scheme = "nats";
    #! Server hostname
    string host = "localhost";
    #! Server port
    int port = 4222;
    #! Optional username for authentication
    *string username;
    #! Optional password for authentication
    *string password;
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

    #! Parses a NATS URL into components
    /** @param url the NATS URL
        @return a hash<NatsUrlInfo> with parsed URL components

        Supports nats://, tls://, and bare host:port formats.
    */
    static hash<NatsUrlInfo> parseUrl(string url) {
        hash<NatsUrlInfo> result();

        string remaining = url;

        # Parse scheme
        if (remaining =~ /^(nats|tls):\/\//) {
            result.scheme = (remaining =~ x/^(nats|tls)/)[0];
            remaining = regex_subst(remaining, "^(nats|tls):\\/\\/", "");
        }

        # Parse userinfo
        if (remaining =~ /@/) {
            string userinfo = (remaining =~ x/^([^@]+)@/)[0];
            remaining = regex_subst(remaining, "^[^@]+@", "");
            if (userinfo =~ /:/) {
                list<string> parts = userinfo.split(":");
                result.username = parts[0];
                result.password = parts[1];
            } else {
                result.username = userinfo;
            }
        }

        # Parse host:port
        if (remaining =~ /:/) {
            list<string> parts = remaining.split(":");
            result.host = parts[0];
            # Remove trailing path
            string port_str = regex_subst(parts[1], "/.*", "");
            result.port = int(port_str);
        } else {
            # Remove trailing path
            result.host = regex_subst(remaining, "/.*", "");
        }

        if (!result.host.val()) {
            result.host = "localhost";
        }

        return result;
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
        bool tls;
        *list<*string> m = (url =~ x/^([a-z][a-z0-9+.-]*):\/\/(.*)$/is);
        if (m) {
            string scheme = m[0].lwr();
            if (scheme == "natss" || scheme == "tls") {
                tls = True;
                # the client library and its sandbox checks know the "tls" scheme
                url = "tls://" + m[1];
            }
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
            # verify the host name also with a client library that does not verify it by default; a URL that names
            # more than one server leaves the host names to the client library
            if (url !~ /,/) {
                *string host = parse_url(url).host;
                if (host.val()) {
                    tls_opts.expected_hostname = host;
                }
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

    #! Returns the URL (or comma-separated list) with the user information of every server masked
    /** The user information (a user name, a password or a token: everything before the last \c "@" of a server, as
        the C client parses it) is replaced with \c "<masked>"; the scheme, host and port are kept, as in the error
        messages of the binary module

        @since NatsUtil 1.1
    */
    static string getSafeUrl(string url) {
        list<string> rv = ();
        foreach string entry in (url.split(",")) {
            rv += regex_subst(entry, "^((?:[^@]*?://)?).*@", "$1<masked>@", RE_DotAll);
        }
        return rv.join(",");
    }

    public {
        #! The options that configure TLS in @ref getConnectionOptions()
        const TlsOptionKeys = ("ssl_ca_file", "ssl_cert_path", "ssl_key_path", "ssl_verify_cert");
    }
}

} # namespace Nats
