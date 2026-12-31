# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
"""Run the shipped startup methods with a deterministic in-memory transport."""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r'''%modern
class NatsSubscription {
    public {
        bool active = True;
        bool fail;
        list<string> received = ();
    }
    constructor(bool fail) { self.fail = fail; }
    unsubscribe() { active = False; }
}

class NatsChannelSubscription {
    public {
        NatsSubscription subscription;
    }
    constructor(NatsSubscription subscription, int size, auto logger) {
        if (subscription.fail) { throw "START-ERROR", "temporary"; }
        self.subscription = subscription;
    }
    close() {
        subscription.unsubscribe();
        throw "CLOSE-ERROR", "secondary";
    }
}

class Transport {
    public {
        int calls = 0;
        list<NatsSubscription> subs = ();
        string failure;
    }
    constructor(string failure) { self.failure = failure; }
    NatsSubscription subscribe(string subject) {
        if (++calls == 1 && failure == "subscribe") { throw "START-ERROR", "temporary"; }
        NatsSubscription subscription(calls == 1 && failure == "wrap");
        push subs, subscription;
        return subscription;
    }
    NatsSubscription pullSubscribe(string subject, string durable) { return subscribe(subject); }
    NatsChannelSubscription channelSubscribe(string subject, int size, auto logger) {
        return new NatsChannelSubscription(subscribe(subject), size, logger);
    }
    NatsChannelSubscription channelQueueSubscribe(string subject, string queue, int size, auto logger) {
        return channelSubscribe(subject, size, logger);
    }
    publish(string message) {
        foreach NatsSubscription subscription in (subs) {
            if (subscription.active) { push subscription.received, message; }
        }
    }
    flush() {
        if (calls == 1 && failure == "flush") { throw "START-ERROR", "temporary"; }
    }
}

class Provider {
    private {
        Mutex m();
        bool started = False;
        hash<auto> observer_request = {"durable":"test"};
        auto logger;
        Transport js;
        Transport client;
        NatsChannelSubscription csub;
        NatsSubscription nsub;
    }
    public {
        Channel done(1);
    }
    constructor(Transport t) { js = client = t; }
    subscribeLoop() { done.send(True); }
    queueSubscribeLoop() { done.send(True); }
    pullSubscribeLoop() { done.send(True); }
    # STARTUP
}
Transport t("FAILURE");
Provider p(t);
try {
    p.observersReady();
    throw "TEST-ERROR", "expected first failure";
} catch (hash<ExceptionInfo> ex) {
    if (ex.err != "START-ERROR" || ex.desc != "temporary") { rethrow; }
}
foreach NatsSubscription subscription in (t.subs) {
    if (subscription.active) { throw "TEST-ERROR", "partial subscription survived"; }
}
p.observersReady();
p.done.recv();
try {
    p.observersReady();
    throw "TEST-ERROR", "accepted duplicate";
} catch (hash<ExceptionInfo> ex) {
    if (ex.err != "NATS-OBSERVABLE-ERROR") { rethrow; }
}
if (t.calls != 2 || (select t.subs, $1.active).size() != 1) {
    throw "TEST-ERROR", "wrong subscription count";
}
t.publish("one");
t.publish("two");
list<string> delivered = ();
foreach NatsSubscription subscription in (t.subs) {
    delivered += subscription.received;
}
if (delivered != ("one", "two")) { throw "TEST-ERROR", "wrong delivery"; }
'''


class SubscriptionRetry(unittest.TestCase):
    def test_retry(self):
        cases = {
            "NatsDataProvider/NatsSubscribe": ("subscribe", "flush"),
            "NatsDataProvider/NatsQueueSubscribe": ("subscribe", "flush"),
            "NatsJetStreamDataProvider/NatsJSSubscribe": ("subscribe", "wrap"),
            "NatsJetStreamDataProvider/NatsJSPullSubscribe": ("subscribe",),
        }
        for provider, failures in cases.items():
            path = ROOT / "qlib" / (provider + "EventDataProvider.qc")
            source = path.read_text()
            start = source.index("    observersReady() {")
            method = source[start:source.index("\n    }", start) + 6]
            for failure in failures:
                code = PROGRAM.replace("# STARTUP", method).replace("FAILURE", failure)
                for mode in ("ast", "ir", "jit", "tiered"):
                    with self.subTest(provider=path.stem, failure=failure, mode=mode):
                        result = subprocess.run(["qore", "--exec-mode=" + mode, "-"], input=code,
                                                text=True, capture_output=True, timeout=15)
                        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
