/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsSubscription.cpp QoreNatsSubscription implementation */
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

#include "QoreNatsSubscription.h"

QoreNatsSubscription::QoreNatsSubscription(natsSubscription* sub, int64 max_message_size,
        bool is_jetstream, bool settle_oversize)
        : sub(sub), max_message_size(max_message_size),
          is_jetstream(is_jetstream), settle_oversize(settle_oversize) {
}

QoreNatsSubscription::~QoreNatsSubscription() {
    if (creator.isForkedChild()) {
        // the subscription and its message belong to the parent (see NatsCreatorProcess)
        return;
    }
    lastMsg.reset();
    if (sub) {
        natsSubscription_Destroy(sub);
        sub = nullptr;
    }
}

QoreNatsSubscription::OversizedMsgInfo QoreNatsSubscription::handleOversizedMsg(natsMsg* msg,
        int data_len) const {
    OversizedMsgInfo info;
    info.data_len = data_len;
    if (is_jetstream && settle_oversize) {
        // Messages are settled only for JetStream subscriptions with explicit acknowledgement
        info.settle_attempted = true;
        info.settle_status = natsMsg_Term(msg, nullptr);
    }
    return info;
}

void QoreNatsSubscription::raiseOversizeError(const OversizedMsgInfo& info,
        ExceptionSink* xsink) const {
    if (info.settle_attempted && info.settle_status != NATS_OK) {
        xsink->raiseException("NATS-MESSAGE-TOO-LARGE",
            "received NATS message payload of %d bytes exceeds maximum allowed size of " QLLD " bytes "
            "(failed to settle message: %s)",
            info.data_len, max_message_size, natsStatus_GetText(info.settle_status));
        return;
    }
    xsink->raiseException("NATS-MESSAGE-TOO-LARGE",
        "received NATS message payload of %d bytes exceeds maximum allowed size of " QLLD " bytes",
        info.data_len, max_message_size);
}

QoreHashNode* QoreNatsSubscription::nextMsg(int64 timeout_ms, ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return nullptr;
    }

    // Check for cancellation before starting
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    {
        OversizedMsgInfo deferred{};
        bool has_deferred = false;
        NatsMsgPtr old_msg;
        {
            AutoLocker al(state_lock);
            if (!deferred_oversize.empty()) {
                deferred = deferred_oversize.front();
                deferred_oversize.pop_front();
                old_msg = std::move(lastMsg);
                has_deferred = true;
            }
        }
        old_msg.reset();
        if (has_deferred) {
            raiseOversizeError(deferred, xsink);
            return nullptr;
        }
    }

    int64 remaining_ms = timeout_ms;
    bool infinite = (timeout_ms < 0);

    while (true) {
        // Check for cancellation
        if (qore_check_cancel(xsink)) {
            return nullptr;
        }

        int64 effective_timeout = infinite ? QORE_IO_POLL_INTERVAL_MS :
            (remaining_ms > QORE_IO_POLL_INTERVAL_MS ? QORE_IO_POLL_INTERVAL_MS : remaining_ms);

        natsMsg* raw_msg = nullptr;
        natsStatus s = natsSubscription_NextMsg(&raw_msg, sub, effective_timeout);

        if (s == NATS_OK) {
            NatsMsgPtr msg(raw_msg, NatsMsgDeleter{creator});
            if (max_message_size > 0) {
                int data_len = natsMsg_GetDataLength(msg.get());
                if (data_len > max_message_size) {
                    OversizedMsgInfo info = handleOversizedMsg(msg.get(), data_len);
                    msg.reset();
                    setLastMsg(nullptr);
                    raiseOversizeError(info, xsink);
                    return nullptr;
                }
            }

            // Convert to hash before publishing msg to lastMsg so no concurrent reader can race with conversion
            QoreHashNode* h = nats_msg_to_hash(msg.get(), xsink);
            if (*xsink) {
                setLastMsg(nullptr);
                return nullptr;
            }

            // Swap lastMsg under lock and destroy old message outside lock
            NatsMsgPtr old_msg;
            {
                AutoLocker al(state_lock);
                old_msg = std::move(lastMsg);
                lastMsg = std::move(msg);
            }
            old_msg.reset();
            return h;
        }

        if (s == NATS_TIMEOUT) {
            // Check if overall timeout exceeded
            if (!infinite) {
                remaining_ms -= effective_timeout;
                if (remaining_ms <= 0) {
                    // Timeout - return nullptr (not an error)
                    return nullptr;
                }
            }
            // Otherwise continue polling
            continue;
        }

        if (s == NATS_MAX_DELIVERED_MSGS || s == NATS_INVALID_SUBSCRIPTION) {
            // Auto-unsubscribe limit reached or subscription drained/closed - not an error
            return nullptr;
        }

        // Real error
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get next message");
        return nullptr;
    }
}

int QoreNatsSubscription::unsubscribe(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    natsStatus s = natsSubscription_Unsubscribe(sub);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to unsubscribe");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::autoUnsubscribe(int max, ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    natsStatus s = natsSubscription_AutoUnsubscribe(sub, max);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to auto-unsubscribe");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::drain(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    natsStatus s = natsSubscription_Drain(sub);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to drain subscription");
        return -1;
    }
    return 0;
}

QoreListNode* QoreNatsSubscription::fetch(int batch, int64 timeout_ms, ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return nullptr;
    }

    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    {
        OversizedMsgInfo deferred{};
        bool has_deferred = false;
        NatsMsgPtr old_msg;
        {
            AutoLocker al(state_lock);
            if (!deferred_oversize.empty()) {
                deferred = deferred_oversize.front();
                deferred_oversize.pop_front();
                old_msg = std::move(lastMsg);
                has_deferred = true;
            }
        }
        old_msg.reset();
        if (has_deferred) {
            raiseOversizeError(deferred, xsink);
            return nullptr;
        }
    }

    int64 remaining_ms = timeout_ms;

    while (true) {
        if (qore_check_cancel(xsink)) {
            return nullptr;
        }

        int64 effective_timeout = (remaining_ms > QORE_IO_POLL_INTERVAL_MS)
            ? QORE_IO_POLL_INTERVAL_MS : remaining_ms;

        natsMsgList list{};
        jsErrCode jerr{};
        natsStatus s = natsSubscription_Fetch(&list, sub, batch, effective_timeout, &jerr);

        if (s == NATS_OK) {
            ReferenceHolder<QoreListNode> result(
                new QoreListNode(hashdeclNatsMsgInfo->getTypeInfo(true)), xsink);
            NatsMsgPtr batch_last;
            std::deque<OversizedMsgInfo> batch_oversize;
            for (int i = 0; i < list.Count; ++i) {
                NatsMsgPtr msg(list.Msgs[i], NatsMsgDeleter{creator});
                list.Msgs[i] = nullptr;
                if (max_message_size > 0) {
                    int data_len = natsMsg_GetDataLength(msg.get());
                    if (data_len > max_message_size) {
                        batch_oversize.push_back(handleOversizedMsg(msg.get(), data_len));
                        continue;
                    }
                }

                QoreHashNode* h = nats_msg_to_hash(msg.get(), xsink);
                if (*xsink) {
                    natsMsgList_Destroy(&list);
                    NatsMsgPtr old_msg;
                    {
                        AutoLocker al(state_lock);
                        for (const auto& ov : batch_oversize) {
                            deferred_oversize.push_back(ov);
                        }
                        old_msg = std::move(lastMsg);
                    }
                    old_msg.reset();
                    return nullptr;
                }
                batch_last = std::move(msg);
                result->push(h, xsink);
            }
            natsMsgList_Destroy(&list);

            NatsMsgPtr old_msg;
            OversizedMsgInfo immediate_oversize{};
            bool raise_now = false;
            {
                AutoLocker al(state_lock);
                for (const auto& ov : batch_oversize) {
                    deferred_oversize.push_back(ov);
                }
                if (batch_last) {
                    old_msg = std::move(lastMsg);
                    lastMsg = std::move(batch_last);
                } else if (result->empty() && !deferred_oversize.empty()) {
                    immediate_oversize = deferred_oversize.front();
                    deferred_oversize.pop_front();
                    old_msg = std::move(lastMsg);
                    raise_now = true;
                }
            }
            old_msg.reset();
            if (!result->empty()) {
                return result.release();
            }
            if (raise_now) {
                raiseOversizeError(immediate_oversize, xsink);
                return nullptr;
            }
            return result.release();
        }

        if (s == NATS_TIMEOUT) {
            remaining_ms -= effective_timeout;
            if (remaining_ms <= 0) {
                return new QoreListNode(hashdeclNatsMsgInfo->getTypeInfo(true));
            }
            continue;
        }

        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to fetch messages");
        return nullptr;
    }
}

int QoreNatsSubscription::waitForDrainCompletion(int64 timeout_ms, ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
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

        natsStatus s = natsSubscription_WaitForDrainCompletion(sub, effective_timeout);
        if (s == NATS_OK) {
            return 0;
        }

        if (s == NATS_TIMEOUT) {
            remaining_ms -= effective_timeout;
            if (remaining_ms <= 0) {
                nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s,
                    "failed waiting for drain completion");
                return -1;
            }
            continue;
        }

        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s,
            "failed waiting for drain completion");
        return -1;
    }
}

bool QoreNatsSubscription::isValid() const {
    return sub && natsSubscription_IsValid(sub);
}

int64 QoreNatsSubscription::getPendingMsgs(ExceptionSink* xsink) const {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    int msgs = 0;
    int bytes = 0;
    natsStatus s = natsSubscription_GetPending(sub, &msgs, &bytes);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get pending count");
        return -1;
    }
    return msgs;
}

void QoreNatsSubscription::setLastMsg(natsMsg* msg) {
    NatsMsgPtr next_msg(msg, NatsMsgDeleter{creator});
    NatsMsgPtr old_msg;
    {
        AutoLocker al(state_lock);
        old_msg = std::move(lastMsg);
        lastMsg = std::move(next_msg);
    }
    old_msg.reset();
}

int QoreNatsSubscription::ack(ExceptionSink* xsink) {
    if (!is_jetstream) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "subscription is not a JetStream subscription");
        return -1;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "no message to acknowledge");
        return -1;
    }
    natsStatus s = natsMsg_Ack(msg.get(), nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s, "failed to acknowledge message");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::nak(ExceptionSink* xsink) {
    if (!is_jetstream) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "subscription is not a JetStream subscription");
        return -1;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "no message to negative-acknowledge");
        return -1;
    }
    natsStatus s = natsMsg_Nak(msg.get(), nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to negative-acknowledge message");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::inProgress(ExceptionSink* xsink) {
    if (!is_jetstream) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "subscription is not a JetStream subscription");
        return -1;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        xsink->raiseException("NATS-JETSTREAM-ERROR",
            "no message to mark as in-progress");
        return -1;
    }
    natsStatus s = natsMsg_InProgress(msg.get(), nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to mark message as in-progress");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::term(ExceptionSink* xsink) {
    if (!is_jetstream) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "subscription is not a JetStream subscription");
        return -1;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        xsink->raiseException("NATS-JETSTREAM-ERROR",
            "no message to terminate");
        return -1;
    }
    natsStatus s = natsMsg_Term(msg.get(), nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to terminate message delivery");
        return -1;
    }
    return 0;
}

int QoreNatsSubscription::nakWithDelay(int64 delay_ms, ExceptionSink* xsink) {
    if (!is_jetstream) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "subscription is not a JetStream subscription");
        return -1;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR",
            "no message to negative-acknowledge with delay");
        return -1;
    }
    natsStatus s = natsMsg_NakWithDelay(msg.get(), delay_ms * 1000000LL, nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s,
            "failed to negative-acknowledge message with delay");
        return -1;
    }
    return 0;
}

const char* QoreNatsSubscription::getSubject() const {
    if (!sub) {
        return "";
    }
    return natsSubscription_GetSubject(sub);
}

int64 QoreNatsSubscription::getId() const {
    if (!sub) {
        return -1;
    }
    return natsSubscription_GetID(sub);
}

QoreHashNode* QoreNatsSubscription::getPending(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return nullptr;
    }
    int msgs = 0, bytes = 0;
    natsStatus s = natsSubscription_GetPending(sub, &msgs, &bytes);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get pending counts");
        return nullptr;
    }
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(autoTypeInfo), xsink);
    h->setKeyValue("msgs", (int64)msgs, xsink);
    if (!*xsink) {
        h->setKeyValue("bytes", (int64)bytes, xsink);
    }
    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

int64 QoreNatsSubscription::getDelivered(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    int64_t msgs = 0;
    natsStatus s = natsSubscription_GetDelivered(sub, &msgs);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get delivered count");
        return -1;
    }
    return (int64)msgs;
}

int64 QoreNatsSubscription::getDropped(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    int64_t msgs = 0;
    natsStatus s = natsSubscription_GetDropped(sub, &msgs);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get dropped count");
        return -1;
    }
    return (int64)msgs;
}

QoreHashNode* QoreNatsSubscription::getSubscriptionStats(ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return nullptr;
    }

    int pendingMsgs = 0, pendingBytes = 0;
    int maxPendingMsgs = 0, maxPendingBytes = 0;
    int64_t deliveredMsgs = 0, droppedMsgs = 0;
    natsStatus s = natsSubscription_GetStats(sub, &pendingMsgs, &pendingBytes,
        &maxPendingMsgs, &maxPendingBytes, &deliveredMsgs, &droppedMsgs);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to get subscription stats");
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsSubscriptionStats, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }

    const char* subject = natsSubscription_GetSubject(sub);
    if (subject) {
        h->setKeyValue("subject", new QoreStringNode(subject), xsink);
        if (*xsink) {
            return nullptr;
        }
    }
    if (!*xsink) {
        h->setKeyValue("id", (int64)natsSubscription_GetID(sub), xsink);
    }
    if (!*xsink) {
        h->setKeyValue("pending_msgs", (int64)pendingMsgs, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("pending_bytes", (int64)pendingBytes, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("delivered_msgs", (int64)deliveredMsgs, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("dropped_msgs", (int64)droppedMsgs, xsink);
    }
    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

int QoreNatsSubscription::setPendingLimits(int msg_limit, int bytes_limit,
        ExceptionSink* xsink) {
    if (!sub) {
        xsink->raiseException("NATS-SUBSCRIBE-ERROR", "subscription is not valid");
        return -1;
    }
    natsStatus s = natsSubscription_SetPendingLimits(sub, msg_limit, bytes_limit);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-SUBSCRIBE-ERROR", s, "failed to set pending limits");
        return -1;
    }
    return 0;
}

QoreHashNode* QoreNatsSubscription::getMetadata(ExceptionSink* xsink) {
    if (!is_jetstream) {
        return nullptr;
    }
    NatsMsgPtr msg;
    {
        AutoLocker al(state_lock);
        msg = lastMsg;
    }
    if (!msg) {
        return nullptr;
    }

    jsMsgMetaData* meta = nullptr;
    natsStatus s = natsMsg_GetMetaData(&meta, msg.get());
    if (s != NATS_OK) {
        // Not a JetStream message or no metadata - not an error
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsJSMsgMetadata, xsink), xsink);
    if (*xsink) {
        jsMsgMetaData_Destroy(meta);
        return nullptr;
    }

    if (meta->Domain) {
        h->setKeyValue("domain", new QoreStringNode(meta->Domain), xsink);
    }
    if (!*xsink && meta->Stream) {
        h->setKeyValue("stream", new QoreStringNode(meta->Stream), xsink);
    }
    if (!*xsink && meta->Consumer) {
        h->setKeyValue("consumer", new QoreStringNode(meta->Consumer), xsink);
    }
    if (!*xsink) {
        h->setKeyValue("num_delivered", (int64)meta->NumDelivered, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("stream_seq", (int64)meta->Sequence.Stream, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("consumer_seq", (int64)meta->Sequence.Consumer, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("num_pending", (int64)meta->NumPending, xsink);
    }
    if (!*xsink && meta->Timestamp > 0) {
        int64 us = meta->Timestamp / 1000;
        h->setKeyValue("timestamp",
            DateTimeNode::makeAbsolute(currentTZ(), us / 1000000, (int)(us % 1000000)),
            xsink);
    }

    jsMsgMetaData_Destroy(meta);

    if (*xsink) {
        return nullptr;
    }
    return h.release();
}
