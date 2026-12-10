#!/bin/bash
# Test the compiled modules with the given Qore command prefix (e.g. gosu qore:qore).
set -eo pipefail

cd "$(dirname "$0")/../.."
export QORE_MODULE_DIR="$PWD/build/qlib-qmod:$PWD/build:$PWD/qlib${QORE_MODULE_DIR:+:$QORE_MODULE_DIR}"
# the TLS tests fail instead of skipping if they cannot run (no openssl command or process module)
export QORE_NATS_TEST_NO_SKIP=1

{
    test/docker_test/check-i18n.sh
    # Most qtests prepend the checkout's qlib directory. Its CMake links must lead to the same build.
    QORE_MODULE_DIR="$PWD/qlib:$QORE_MODULE_DIR" test/docker_test/check-loaded-modules.sh "$PWD/build" "$@"
    for test in test/*.qtest; do
        "$@" qore --enable-debug "$test" -vv
    done
    test/docker_test/check-loaded-modules.sh "$PWD/build" "$@"
} 2>&1 | awk '
    { print; fflush() }
    /BINARY-MODULE-SOURCE-FALLBACK:/ { fallback = 1 }
    /warning: (binary|AOT) module .*; loading source module / { fallback = 1 }
    /warning: [0-9]+ AOT modules? (was|were) loaded from (its|their) source because / { fallback = 1 }
    END {
        if (fallback) {
            print "ERROR: Qore loaded source after a compiled module failed to load" > "/dev/stderr"
            exit 1
        }
    }'
