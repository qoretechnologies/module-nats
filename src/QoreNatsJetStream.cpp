/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsJetStream.cpp QoreNatsJetStream implementation */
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

#include "QoreNatsJetStream.h"
#include "QoreNatsSubscription.h"
#include "QoreNatsKVStore.h"

#include <cstring>
#include <deque>
#include <string>

struct NatsStringStorage {
    std::deque<std::string> strings;

    const char* add(const QoreValue& v) {
        QoreStringValueHelper str(v);
        strings.emplace_back(str->c_str(), str->size());
        return strings.back().c_str();
    }
};

QoreNatsJetStream::QoreNatsJetStream(natsConnection* conn, ExceptionSink* xsink, int64 max_message_size)
        : conn(conn), max_message_size(max_message_size) {
    jsOptions jo;
    jsOptions_Init(&jo);
    natsStatus s = natsConnection_JetStream(&js, conn, &jo);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to create JetStream context");
    }
}

QoreNatsJetStream::~QoreNatsJetStream() {
    if (creator.isForkedChild()) {
        // the context belongs to the parent (see NatsCreatorProcess)
        return;
    }
    if (js) {
        jsCtx_Destroy(js);
        js = nullptr;
    }
}

int QoreNatsJetStream::configureStreamConfig(jsStreamConfig* cfg,
        const QoreHashNode* config, NatsStringStorage& strings, ExceptionSink* xsink) {
    jsStreamConfig_Init(cfg);

    QoreValue v = config->getKeyValue("name");
    if (v.getType() == NT_STRING) {
        cfg->Name = strings.add(v);
    }

    v = config->getKeyValue("description");
    if (v.getType() == NT_STRING) {
        cfg->Description = strings.add(v);
    }

    v = config->getKeyValue("subjects");
    if (v.getType() == NT_LIST) {
        const QoreListNode* subjects = v.get<const QoreListNode>();
        cfg->SubjectsLen = (int)subjects->size();
        // Allocate array of const char*
        const char** subj_arr = (const char**)malloc(sizeof(const char*) * cfg->SubjectsLen);
        if (!subj_arr) {
            xsink->raiseException("NATS-JETSTREAM-ERROR", "memory allocation failed for %d subjects",
                cfg->SubjectsLen);
            return -1;
        }
        for (int i = 0; i < cfg->SubjectsLen; ++i) {
            QoreValue sv = subjects->retrieveEntry(i);
            if (sv.getType() == NT_STRING) {
                subj_arr[i] = strings.add(sv);
            } else {
                subj_arr[i] = "";
            }
        }
        cfg->Subjects = subj_arr;
    }

    v = config->getKeyValue("retention");
    if (v.getType() == NT_INT) {
        cfg->Retention = (jsRetentionPolicy)v.getAsBigInt();
    }

    v = config->getKeyValue("max_msgs");
    if (v.getType() == NT_INT) {
        cfg->MaxMsgs = v.getAsBigInt();
    }

    v = config->getKeyValue("max_bytes");
    if (v.getType() == NT_INT) {
        cfg->MaxBytes = v.getAsBigInt();
    }

    v = config->getKeyValue("max_age");
    if (v.getType() == NT_INT) {
        cfg->MaxAge = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("max_msg_size");
    if (v.getType() == NT_INT) {
        cfg->MaxMsgSize = (int32_t)v.getAsBigInt();
    }

    v = config->getKeyValue("storage");
    if (v.getType() == NT_INT) {
        cfg->Storage = (jsStorageType)v.getAsBigInt();
    }

    v = config->getKeyValue("num_replicas");
    if (v.getType() == NT_INT) {
        cfg->Replicas = (int)v.getAsBigInt();
    }

    v = config->getKeyValue("discard");
    if (v.getType() == NT_INT) {
        cfg->Discard = (jsDiscardPolicy)v.getAsBigInt();
    }

    v = config->getKeyValue("max_msgs_per_subject");
    if (v.getType() == NT_INT) {
        cfg->MaxMsgsPerSubject = v.getAsBigInt();
    }

    v = config->getKeyValue("max_consumers");
    if (v.getType() == NT_INT) {
        cfg->MaxConsumers = v.getAsBigInt();
    }

    v = config->getKeyValue("duplicate_window_ms");
    if (v.getType() == NT_INT) {
        cfg->Duplicates = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("sealed");
    if (v.getType() == NT_BOOLEAN) {
        cfg->Sealed = v.getAsBool();
    }

    v = config->getKeyValue("deny_delete");
    if (v.getType() == NT_BOOLEAN) {
        cfg->DenyDelete = v.getAsBool();
    }

    v = config->getKeyValue("deny_purge");
    if (v.getType() == NT_BOOLEAN) {
        cfg->DenyPurge = v.getAsBool();
    }

    v = config->getKeyValue("allow_rollup");
    if (v.getType() == NT_BOOLEAN) {
        cfg->AllowRollup = v.getAsBool();
    }

    v = config->getKeyValue("no_ack");
    if (v.getType() == NT_BOOLEAN) {
        cfg->NoAck = v.getAsBool();
    }

    v = config->getKeyValue("allow_direct");
    if (v.getType() == NT_BOOLEAN) {
        cfg->AllowDirect = v.getAsBool();
    }

    v = config->getKeyValue("mirror_direct");
    if (v.getType() == NT_BOOLEAN) {
        cfg->MirrorDirect = v.getAsBool();
    }

    v = config->getKeyValue("discard_new_per_subject");
    if (v.getType() == NT_BOOLEAN) {
        cfg->DiscardNewPerSubject = v.getAsBool();
    }

    return 0;
}

QoreHashNode* QoreNatsJetStream::streamInfoToHash(jsStreamInfo* info,
        ExceptionSink* xsink) {
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsStreamInfo, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }

    // Config sub-hash
    ReferenceHolder<QoreHashNode> cfg(new QoreHashNode(hashdeclNatsStreamConfig, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }
    if (info->Config) {
        if (info->Config->Name) {
            cfg->setKeyValue("name", new QoreStringNode(info->Config->Name), xsink);
        }
        if (!*xsink && info->Config->Description) {
            cfg->setKeyValue("description", new QoreStringNode(info->Config->Description), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("retention", (int64)info->Config->Retention, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_msgs", (int64)info->Config->MaxMsgs, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_bytes", (int64)info->Config->MaxBytes, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_age", (int64)(info->Config->MaxAge / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_msg_size", (int64)info->Config->MaxMsgSize, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("storage", (int64)info->Config->Storage, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("num_replicas", (int64)info->Config->Replicas, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("discard", (int64)info->Config->Discard, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_msgs_per_subject", (int64)info->Config->MaxMsgsPerSubject, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_consumers", (int64)info->Config->MaxConsumers, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("duplicate_window_ms",
                (int64)(info->Config->Duplicates / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("sealed", info->Config->Sealed, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("deny_delete", info->Config->DenyDelete, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("deny_purge", info->Config->DenyPurge, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("allow_rollup", info->Config->AllowRollup, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("no_ack", info->Config->NoAck, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("allow_direct", info->Config->AllowDirect, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("mirror_direct", info->Config->MirrorDirect, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("discard_new_per_subject",
                info->Config->DiscardNewPerSubject, xsink);
        }
        if (*xsink) {
            return nullptr;
        }

        // Subjects
        if (info->Config->SubjectsLen > 0 && info->Config->Subjects) {
            ReferenceHolder<QoreListNode> subjects(new QoreListNode(stringTypeInfo), xsink);
            for (int i = 0; i < info->Config->SubjectsLen; ++i) {
                subjects->push(new QoreStringNode(info->Config->Subjects[i]), xsink);
                if (*xsink) {
                    return nullptr;
                }
            }
            cfg->setKeyValue("subjects", subjects.release(), xsink);
        }
    }
    if (*xsink) {
        return nullptr;
    }
    h->setKeyValue("config", cfg.release(), xsink);

    if (!*xsink) {
        h->setKeyValue("messages", (int64)info->State.Msgs, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("bytes", (int64)info->State.Bytes, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("first_seq", (int64)info->State.FirstSeq, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("last_seq", (int64)info->State.LastSeq, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("consumer_count", (int64)info->State.Consumers, xsink);
    }
    if (*xsink) {
        return nullptr;
    }

    return h.release();
}

QoreHashNode* QoreNatsJetStream::addStream(const QoreHashNode* config,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsStreamConfig cfg;
    NatsStringStorage strings;
    configureStreamConfig(&cfg, config, strings, xsink);
    if (*xsink) {
        if (cfg.Subjects) {
            free((void*)cfg.Subjects);
        }
        return nullptr;
    }

    jsStreamInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_AddStream(&info, js, &cfg, nullptr, &jerr);

    if (cfg.Subjects) {
        free((void*)cfg.Subjects);
    }

    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr, "failed to add stream");
        return nullptr;
    }

    QoreHashNode* rv = streamInfoToHash(info, xsink);
    jsStreamInfo_Destroy(info);
    return rv;
}

QoreHashNode* QoreNatsJetStream::updateStream(const QoreHashNode* config,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsStreamConfig cfg;
    NatsStringStorage strings;
    configureStreamConfig(&cfg, config, strings, xsink);
    if (*xsink) {
        if (cfg.Subjects) {
            free((void*)cfg.Subjects);
        }
        return nullptr;
    }

    jsStreamInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_UpdateStream(&info, js, &cfg, nullptr, &jerr);

    if (cfg.Subjects) {
        free((void*)cfg.Subjects);
    }

    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr, "failed to update stream");
        return nullptr;
    }

    QoreHashNode* rv = streamInfoToHash(info, xsink);
    jsStreamInfo_Destroy(info);
    return rv;
}

int QoreNatsJetStream::deleteStream(const char* name, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsErrCode jerr{};
    natsStatus s = js_DeleteStream(js, name, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to delete stream '%s'", name);
        return -1;
    }
    return 0;
}

QoreHashNode* QoreNatsJetStream::getStreamInfo(const char* name, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsStreamInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_GetStreamInfo(&info, js, name, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to get stream info for '%s'", name);
        return nullptr;
    }

    QoreHashNode* rv = streamInfoToHash(info, xsink);
    jsStreamInfo_Destroy(info);
    return rv;
}

int QoreNatsJetStream::purgeStream(const char* name, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsErrCode jerr{};
    natsStatus s = js_PurgeStream(js, name, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to purge stream '%s'", name);
        return -1;
    }
    return 0;
}

int QoreNatsJetStream::configureConsumerConfig(jsConsumerConfig* cfg,
        const QoreHashNode* config, NatsStringStorage& strings, ExceptionSink* xsink) {
    jsConsumerConfig_Init(cfg);

    QoreValue v = config->getKeyValue("durable_name");
    if (v.getType() == NT_STRING) {
        cfg->Durable = strings.add(v);
    }

    v = config->getKeyValue("deliver_subject");
    if (v.getType() == NT_STRING) {
        cfg->DeliverSubject = strings.add(v);
    }

    v = config->getKeyValue("deliver_group");
    if (v.getType() == NT_STRING) {
        cfg->DeliverGroup = strings.add(v);
    }

    v = config->getKeyValue("description");
    if (v.getType() == NT_STRING) {
        cfg->Description = strings.add(v);
    }

    v = config->getKeyValue("ack_policy");
    if (v.getType() == NT_INT) {
        // Keep the public Qore values stable; nats.c uses a different enum order.
        switch (v.getAsBigInt()) {
            case 0: cfg->AckPolicy = js_AckNone; break;
            case 1: cfg->AckPolicy = js_AckAll; break;
            case 2: cfg->AckPolicy = js_AckExplicit; break;
            default:
                xsink->raiseException("NATS-JETSTREAM-ERROR", "invalid acknowledgment policy: %lld",
                    static_cast<long long>(v.getAsBigInt()));
                return -1;
        }
    }

    v = config->getKeyValue("ack_wait");
    if (v.getType() == NT_INT) {
        cfg->AckWait = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("deliver_policy");
    if (v.getType() == NT_INT) {
        cfg->DeliverPolicy = (jsDeliverPolicy)v.getAsBigInt();
    }

    v = config->getKeyValue("opt_start_seq");
    if (v.getType() == NT_INT) {
        cfg->OptStartSeq = (uint64_t)v.getAsBigInt();
    }

    v = config->getKeyValue("replay_policy");
    if (v.getType() == NT_INT) {
        cfg->ReplayPolicy = (jsReplayPolicy)v.getAsBigInt();
    }

    v = config->getKeyValue("filter_subject");
    if (v.getType() == NT_STRING) {
        cfg->FilterSubject = strings.add(v);
    }

    v = config->getKeyValue("max_deliver");
    if (v.getType() == NT_INT) {
        cfg->MaxDeliver = (int)v.getAsBigInt();
    }

    v = config->getKeyValue("max_ack_pending");
    if (v.getType() == NT_INT) {
        cfg->MaxAckPending = (int)v.getAsBigInt();
    }

    v = config->getKeyValue("name");
    if (v.getType() == NT_STRING) {
        cfg->Name = strings.add(v);
    }

    v = config->getKeyValue("back_off");
    if (v.getType() == NT_LIST) {
        const QoreListNode* bo = v.get<const QoreListNode>();
        cfg->BackOffLen = (int)bo->size();
        if (cfg->BackOffLen > 0) {
            cfg->BackOff = (int64_t*)malloc(sizeof(int64_t) * cfg->BackOffLen);
            if (!cfg->BackOff) {
                xsink->raiseException("NATS-JETSTREAM-ERROR",
                    "memory allocation failed for %d back_off entries", cfg->BackOffLen);
                return -1;
            }
            for (int i = 0; i < cfg->BackOffLen; ++i) {
                QoreValue bv = bo->retrieveEntry(i);
                cfg->BackOff[i] = bv.getType() == NT_INT
                    ? bv.getAsBigInt() * 1000000LL : 0;  // ms to ns
            }
        }
    }

    v = config->getKeyValue("rate_limit_bps");
    if (v.getType() == NT_INT) {
        cfg->RateLimit = (uint64_t)v.getAsBigInt();
    }

    v = config->getKeyValue("flow_control");
    if (v.getType() == NT_BOOLEAN) {
        cfg->FlowControl = v.getAsBool();
    }

    v = config->getKeyValue("heartbeat_ms");
    if (v.getType() == NT_INT) {
        cfg->Heartbeat = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("headers_only");
    if (v.getType() == NT_BOOLEAN) {
        cfg->HeadersOnly = v.getAsBool();
    }

    v = config->getKeyValue("max_request_batch");
    if (v.getType() == NT_INT) {
        cfg->MaxRequestBatch = v.getAsBigInt();
    }

    v = config->getKeyValue("max_request_expires_ms");
    if (v.getType() == NT_INT) {
        cfg->MaxRequestExpires = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("max_request_max_bytes");
    if (v.getType() == NT_INT) {
        cfg->MaxRequestMaxBytes = v.getAsBigInt();
    }

    v = config->getKeyValue("inactive_threshold_ms");
    if (v.getType() == NT_INT) {
        cfg->InactiveThreshold = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("num_replicas");
    if (v.getType() == NT_INT) {
        cfg->Replicas = v.getAsBigInt();
    }

    v = config->getKeyValue("memory_storage");
    if (v.getType() == NT_BOOLEAN) {
        cfg->MemoryStorage = v.getAsBool();
    }

    v = config->getKeyValue("filter_subjects");
    if (v.getType() == NT_LIST) {
        const QoreListNode* fs = v.get<const QoreListNode>();
        cfg->FilterSubjectsLen = (int)fs->size();
        if (cfg->FilterSubjectsLen > 0) {
            cfg->FilterSubjects = (const char**)malloc(
                sizeof(const char*) * cfg->FilterSubjectsLen);
            if (!cfg->FilterSubjects) {
                xsink->raiseException("NATS-JETSTREAM-ERROR",
                    "memory allocation failed for %d filter subjects",
                    cfg->FilterSubjectsLen);
                return -1;
            }
            for (int i = 0; i < cfg->FilterSubjectsLen; ++i) {
                QoreValue sv = fs->retrieveEntry(i);
                cfg->FilterSubjects[i] = sv.getType() == NT_STRING
                    ? strings.add(sv) : "";
            }
        }
    }

    v = config->getKeyValue("sample_frequency");
    if (v.getType() == NT_STRING) {
        cfg->SampleFrequency = strings.add(v);
    }

    return 0;
}

QoreHashNode* QoreNatsJetStream::consumerInfoToHash(jsConsumerInfo* info,
        ExceptionSink* xsink) {
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsConsumerInfo, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }

    // Config sub-hash
    ReferenceHolder<QoreHashNode> cfg(new QoreHashNode(hashdeclNatsConsumerConfig, xsink), xsink);
    if (*xsink) {
        return nullptr;
    }
    if (info->Config) {
        if (info->Config->Durable) {
            cfg->setKeyValue("durable_name", new QoreStringNode(info->Config->Durable), xsink);
        }
        if (!*xsink && info->Config->DeliverSubject) {
            cfg->setKeyValue("deliver_subject",
                new QoreStringNode(info->Config->DeliverSubject), xsink);
        }
        if (!*xsink && info->Config->DeliverGroup) {
            cfg->setKeyValue("deliver_group",
                new QoreStringNode(info->Config->DeliverGroup), xsink);
        }
        if (!*xsink && info->Config->Description) {
            cfg->setKeyValue("description",
                new QoreStringNode(info->Config->Description), xsink);
        }
        if (!*xsink) {
            int64 policy;
            switch (info->Config->AckPolicy) {
                case js_AckNone: policy = 0; break;
                case js_AckAll: policy = 1; break;
                case js_AckExplicit: policy = 2; break;
                default:
                    xsink->raiseException("NATS-JETSTREAM-ERROR", "unknown server acknowledgment policy");
                    return nullptr;
            }
            cfg->setKeyValue("ack_policy", policy, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("ack_wait", (int64)(info->Config->AckWait / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("deliver_policy", (int64)info->Config->DeliverPolicy, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("replay_policy", (int64)info->Config->ReplayPolicy, xsink);
        }
        if (!*xsink && info->Config->FilterSubject) {
            cfg->setKeyValue("filter_subject",
                new QoreStringNode(info->Config->FilterSubject), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_deliver", (int64)info->Config->MaxDeliver, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_ack_pending", (int64)info->Config->MaxAckPending, xsink);
        }
        if (!*xsink && info->Config->Name) {
            cfg->setKeyValue("name", new QoreStringNode(info->Config->Name), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("rate_limit_bps", (int64)info->Config->RateLimit, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("flow_control", info->Config->FlowControl, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("heartbeat_ms",
                (int64)(info->Config->Heartbeat / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("headers_only", info->Config->HeadersOnly, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_request_batch", (int64)info->Config->MaxRequestBatch, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_request_expires_ms",
                (int64)(info->Config->MaxRequestExpires / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("max_request_max_bytes",
                (int64)info->Config->MaxRequestMaxBytes, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("inactive_threshold_ms",
                (int64)(info->Config->InactiveThreshold / 1000000LL), xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("num_replicas", (int64)info->Config->Replicas, xsink);
        }
        if (!*xsink) {
            cfg->setKeyValue("memory_storage", info->Config->MemoryStorage, xsink);
        }
        if (!*xsink && info->Config->SampleFrequency) {
            cfg->setKeyValue("sample_frequency",
                new QoreStringNode(info->Config->SampleFrequency), xsink);
        }
        if (*xsink) {
            return nullptr;
        }
    }
    h->setKeyValue("config", cfg.release(), xsink);

    if (!*xsink) {
        h->setKeyValue("delivered", (int64)info->Delivered.Consumer, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("ack_pending", static_cast<int64>(info->NumAckPending), xsink);
    }
    if (!*xsink) {
        h->setKeyValue("num_pending", (int64)info->NumPending, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("redelivered", (int64)info->NumRedelivered, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("waiting", (int64)info->NumWaiting, xsink);
    }
    if (*xsink) {
        return nullptr;
    }

    return h.release();
}

QoreHashNode* QoreNatsJetStream::addConsumer(const char* stream,
        const QoreHashNode* config, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerConfig cfg;
    NatsStringStorage strings;
    configureConsumerConfig(&cfg, config, strings, xsink);
    if (*xsink) {
        if (cfg.BackOff) {
            free((void*)cfg.BackOff);
        }
        if (cfg.FilterSubjects) {
            free((void*)cfg.FilterSubjects);
        }
        return nullptr;
    }

    jsConsumerInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_AddConsumer(&info, js, stream, &cfg, nullptr, &jerr);

    if (cfg.BackOff) {
        free((void*)cfg.BackOff);
    }
    if (cfg.FilterSubjects) {
        free((void*)cfg.FilterSubjects);
    }

    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to add consumer to stream '%s'", stream);
        return nullptr;
    }

    QoreHashNode* rv = consumerInfoToHash(info, xsink);
    jsConsumerInfo_Destroy(info);
    return rv;
}

int QoreNatsJetStream::deleteConsumer(const char* stream, const char* consumer,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsErrCode jerr{};
    natsStatus s = js_DeleteConsumer(js, stream, consumer, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to delete consumer '%s' from stream '%s'", consumer, stream);
        return -1;
    }
    return 0;
}

QoreHashNode* QoreNatsJetStream::getConsumerInfo(const char* stream,
        const char* consumer, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_GetConsumerInfo(&info, js, stream, consumer, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to get consumer info for '%s' on stream '%s'", consumer, stream);
        return nullptr;
    }

    QoreHashNode* rv = consumerInfoToHash(info, xsink);
    jsConsumerInfo_Destroy(info);
    return rv;
}

QoreHashNode* QoreNatsJetStream::publish(const char* subject, const void* data,
        int data_len, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsPubAck* pa = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_Publish(&pa, js, subject, data, data_len, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to publish to subject '%s'", subject);
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsPubAck, xsink), xsink);
    if (pa->Stream) {
        h->setKeyValue("stream", new QoreStringNode(pa->Stream), xsink);
    }
    h->setKeyValue("sequence", (int64)pa->Sequence, xsink);
    h->setKeyValue("duplicate", pa->Duplicate, xsink);
    jsPubAck_Destroy(pa);

    return h.release();
}

static bool nats_subject_matches(const char* pattern, const char* subject) {
    while (*pattern && *subject) {
        if (*pattern == '>' && pattern[1] == '\0') {
            return true;
        }
        if (*pattern == '*' && (pattern[1] == '.' || pattern[1] == '\0')) {
            while (*subject && *subject != '.') {
                ++subject;
            }
            ++pattern;
            if (*pattern == '.' && *subject == '.') {
                ++pattern;
                ++subject;
            }
            continue;
        }
        if (*pattern != *subject) {
            return false;
        }
        ++pattern;
        ++subject;
    }
    return *pattern == '\0' && *subject == '\0';
}

QoreNatsSubscription* QoreNatsJetStream::makeSubscription(natsSubscription* sub,
        const char* subject, const char* stream_hint, const char* consumer_hint) {
    bool settle_oversize = false;
    if (max_message_size > 0) {
        jsConsumerInfo* ci = nullptr;
        jsErrCode jerr{};
        natsStatus s = natsSubscription_GetConsumerInfo(&ci, sub, nullptr, &jerr);
        if (s != NATS_OK && consumer_hint && *consumer_hint) {
            // nats.c leaves sub->jsi->consumer unset when binding an existing consumer,
            // so fall back to looking up the consumer info directly via js_GetConsumerInfo().
            if (stream_hint && *stream_hint) {
                s = js_GetConsumerInfo(&ci, js, stream_hint, consumer_hint, nullptr, &jerr);
            } else if (subject && *subject) {
                jsStreamInfoList* slist = nullptr;
                jsErrCode sjerr{};
                if (js_Streams(&slist, js, nullptr, &sjerr) == NATS_OK && slist) {
                    const char* matched_stream = nullptr;
                    for (int i = 0; i < slist->Count && !matched_stream; ++i) {
                        jsStreamInfo* si = slist->List[i];
                        if (!si || !si->Config || !si->Config->Name || !si->Config->Subjects) {
                            continue;
                        }
                        for (int k = 0; k < si->Config->SubjectsLen; ++k) {
                            if (si->Config->Subjects[k]
                                && nats_subject_matches(si->Config->Subjects[k], subject)) {
                                matched_stream = si->Config->Name;
                                break;
                            }
                        }
                    }
                    if (matched_stream) {
                        s = js_GetConsumerInfo(&ci, js, matched_stream, consumer_hint, nullptr, &jerr);
                    }
                    jsStreamInfoList_Destroy(slist);
                }
            }
        }
        if (s == NATS_OK && ci && ci->Config && ci->Config->AckPolicy == js_AckExplicit) {
            settle_oversize = true;
        }
        if (ci) {
            jsConsumerInfo_Destroy(ci);
        }
    }
    return new QoreNatsSubscription(sub, max_message_size, true, settle_oversize);
}

QoreNatsSubscription* QoreNatsJetStream::subscribe(const char* subject,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    natsSubscription* sub = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_SubscribeSync(&sub, js, subject, nullptr, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to subscribe to JetStream subject '%s'", subject);
        return nullptr;
    }
    return makeSubscription(sub, subject);
}

QoreNatsSubscription* QoreNatsJetStream::pullSubscribe(const char* subject,
        const char* durable, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    natsSubscription* sub = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_PullSubscribe(&sub, js, subject, durable, nullptr, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to pull subscribe to JetStream subject '%s' durable '%s'",
            subject, durable);
        return nullptr;
    }
    return makeSubscription(sub, subject, nullptr, durable);
}

QoreHashNode* QoreNatsJetStream::publishWithOptions(const char* subject, const void* data,
        int data_len, const QoreHashNode* pub_opts, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsPubOptions po;
    jsPubOptions_Init(&po);
    NatsStringStorage strings;

    QoreValue v = pub_opts->getKeyValue("max_wait_ms");
    if (v.getType() == NT_INT) {
        po.MaxWait = v.getAsBigInt();
    }

    v = pub_opts->getKeyValue("msg_id");
    if (v.getType() == NT_STRING) {
        po.MsgId = strings.add(v);
    }

    v = pub_opts->getKeyValue("expect_stream");
    if (v.getType() == NT_STRING) {
        po.ExpectStream = strings.add(v);
    }

    v = pub_opts->getKeyValue("expect_last_msg_id");
    if (v.getType() == NT_STRING) {
        po.ExpectLastMsgId = strings.add(v);
    }

    v = pub_opts->getKeyValue("expect_last_seq");
    if (v.getType() == NT_INT) {
        po.ExpectLastSeq = (uint64_t)v.getAsBigInt();
    }

    v = pub_opts->getKeyValue("expect_last_subject_seq");
    if (v.getType() == NT_INT) {
        po.ExpectLastSubjectSeq = (uint64_t)v.getAsBigInt();
    }

    v = pub_opts->getKeyValue("expect_no_message");
    if (v.getType() == NT_BOOLEAN) {
        po.ExpectNoMessage = v.getAsBool();
    }

    jsPubAck* pa = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_Publish(&pa, js, subject, data, data_len, &po, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to publish to subject '%s'", subject);
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsPubAck, xsink), xsink);
    if (pa->Stream) {
        h->setKeyValue("stream", new QoreStringNode(pa->Stream), xsink);
    }
    if (!*xsink) {
        h->setKeyValue("sequence", (int64)pa->Sequence, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("duplicate", pa->Duplicate, xsink);
    }
    jsPubAck_Destroy(pa);

    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

QoreHashNode* QoreNatsJetStream::getAccountInfo(ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsAccountInfo* ai = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_GetAccountInfo(&ai, js, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to get account info");
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsJSAccountInfo, xsink), xsink);
    if (*xsink) {
        jsAccountInfo_Destroy(ai);
        return nullptr;
    }

    h->setKeyValue("memory", (int64)ai->Memory, xsink);
    if (!*xsink) {
        h->setKeyValue("storage", (int64)ai->Store, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("streams", (int64)ai->Streams, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("consumers", (int64)ai->Consumers, xsink);
    }
    if (!*xsink && ai->Domain) {
        h->setKeyValue("domain", new QoreStringNode(ai->Domain), xsink);
    }
    if (!*xsink) {
        h->setKeyValue("api_total", (int64)ai->API.Total, xsink);
    }
    if (!*xsink) {
        h->setKeyValue("api_errors", (int64)ai->API.Errors, xsink);
    }

    // Build limits sub-hash
    if (!*xsink) {
        ReferenceHolder<QoreHashNode> limits(new QoreHashNode(hashdeclNatsJSAccountLimits, xsink), xsink);
        if (!*xsink) {
            limits->setKeyValue("max_memory", (int64)ai->Limits.MaxMemory, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("max_storage", (int64)ai->Limits.MaxStore, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("max_streams", (int64)ai->Limits.MaxStreams, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("max_consumers", (int64)ai->Limits.MaxConsumers, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("max_ack_pending", (int64)ai->Limits.MaxAckPending, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("memory_max_stream_bytes",
                (int64)ai->Limits.MemoryMaxStreamBytes, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("storage_max_stream_bytes",
                (int64)ai->Limits.StoreMaxStreamBytes, xsink);
        }
        if (!*xsink) {
            limits->setKeyValue("max_bytes_required", ai->Limits.MaxBytesRequired, xsink);
        }
        if (!*xsink) {
            h->setKeyValue("limits", limits.release(), xsink);
        }
    }

    jsAccountInfo_Destroy(ai);

    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

QoreListNode* QoreNatsJetStream::listStreams(ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsStreamInfoList* list = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_Streams(&list, js, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr, "failed to list streams");
        return nullptr;
    }

    ReferenceHolder<QoreListNode> rv(new QoreListNode(autoHashTypeInfo), xsink);
    for (int i = 0; i < list->Count; ++i) {
        QoreHashNode* h = streamInfoToHash(list->List[i], xsink);
        if (*xsink) {
            jsStreamInfoList_Destroy(list);
            return nullptr;
        }
        rv->push(h, xsink);
        if (*xsink) {
            jsStreamInfoList_Destroy(list);
            return nullptr;
        }
    }
    jsStreamInfoList_Destroy(list);
    return rv.release();
}

QoreListNode* QoreNatsJetStream::listStreamNames(ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsStreamNamesList* list = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_StreamNames(&list, js, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr, "failed to list stream names");
        return nullptr;
    }

    ReferenceHolder<QoreListNode> rv(new QoreListNode(stringTypeInfo), xsink);
    for (int i = 0; i < list->Count; ++i) {
        rv->push(new QoreStringNode(list->List[i]), xsink);
        if (*xsink) {
            jsStreamNamesList_Destroy(list);
            return nullptr;
        }
    }
    jsStreamNamesList_Destroy(list);
    return rv.release();
}

QoreListNode* QoreNatsJetStream::listConsumers(const char* stream, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerInfoList* list = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_Consumers(&list, js, stream, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to list consumers for stream '%s'", stream);
        return nullptr;
    }

    ReferenceHolder<QoreListNode> rv(new QoreListNode(autoHashTypeInfo), xsink);
    for (int i = 0; i < list->Count; ++i) {
        QoreHashNode* h = consumerInfoToHash(list->List[i], xsink);
        if (*xsink) {
            jsConsumerInfoList_Destroy(list);
            return nullptr;
        }
        rv->push(h, xsink);
        if (*xsink) {
            jsConsumerInfoList_Destroy(list);
            return nullptr;
        }
    }
    jsConsumerInfoList_Destroy(list);
    return rv.release();
}

QoreListNode* QoreNatsJetStream::listConsumerNames(const char* stream, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerNamesList* list = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_ConsumerNames(&list, js, stream, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to list consumer names for stream '%s'", stream);
        return nullptr;
    }

    ReferenceHolder<QoreListNode> rv(new QoreListNode(stringTypeInfo), xsink);
    for (int i = 0; i < list->Count; ++i) {
        rv->push(new QoreStringNode(list->List[i]), xsink);
        if (*xsink) {
            jsConsumerNamesList_Destroy(list);
            return nullptr;
        }
    }
    jsConsumerNamesList_Destroy(list);
    return rv.release();
}

QoreHashNode* QoreNatsJetStream::updateConsumer(const char* stream,
        const QoreHashNode* config, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerConfig cfg;
    NatsStringStorage strings;
    configureConsumerConfig(&cfg, config, strings, xsink);
    if (*xsink) {
        if (cfg.BackOff) {
            free(cfg.BackOff);
        }
        if (cfg.FilterSubjects) {
            free((void*)cfg.FilterSubjects);
        }
        return nullptr;
    }

    jsConsumerInfo* info = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_UpdateConsumer(&info, js, stream, &cfg, nullptr, &jerr);

    if (cfg.BackOff) {
        free(cfg.BackOff);
    }
    if (cfg.FilterSubjects) {
        free((void*)cfg.FilterSubjects);
    }

    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to update consumer on stream '%s'", stream);
        return nullptr;
    }

    QoreHashNode* rv = consumerInfoToHash(info, xsink);
    jsConsumerInfo_Destroy(info);
    return rv;
}

QoreHashNode* QoreNatsJetStream::getMsg(const char* stream, uint64_t seq,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    natsMsg* msg = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_GetMsg(&msg, js, stream, seq, nullptr, &jerr);
    if (s == NATS_NOT_FOUND) {
        return nullptr;
    }
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to get message %llu from stream '%s'",
            (unsigned long long)seq, stream);
        return nullptr;
    }

    if (max_message_size > 0) {
        int data_len = natsMsg_GetDataLength(msg);
        if (data_len > max_message_size) {
            natsMsg_Destroy(msg);
            xsink->raiseException("NATS-MESSAGE-TOO-LARGE",
                "received NATS message payload of %d bytes exceeds maximum allowed size of " QLLD " bytes",
                data_len, max_message_size);
            return nullptr;
        }
    }

    QoreHashNode* rv = nats_msg_to_hash(msg, xsink);
    natsMsg_Destroy(msg);
    return rv;
}

QoreHashNode* QoreNatsJetStream::getLastMsg(const char* stream, const char* subject,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    natsMsg* msg = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_GetLastMsg(&msg, js, stream, subject, nullptr, &jerr);
    if (s == NATS_NOT_FOUND) {
        return nullptr;
    }
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to get last message for subject '%s' from stream '%s'",
            subject, stream);
        return nullptr;
    }

    if (max_message_size > 0) {
        int data_len = natsMsg_GetDataLength(msg);
        if (data_len > max_message_size) {
            natsMsg_Destroy(msg);
            xsink->raiseException("NATS-MESSAGE-TOO-LARGE",
                "received NATS message payload of %d bytes exceeds maximum allowed size of " QLLD " bytes",
                data_len, max_message_size);
            return nullptr;
        }
    }

    QoreHashNode* rv = nats_msg_to_hash(msg, xsink);
    natsMsg_Destroy(msg);
    return rv;
}

int QoreNatsJetStream::deleteMsg(const char* stream, uint64_t seq,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsErrCode jerr{};
    natsStatus s = js_DeleteMsg(js, stream, seq, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to delete message %llu from stream '%s'",
            (unsigned long long)seq, stream);
        return -1;
    }
    return 0;
}

int QoreNatsJetStream::eraseMsg(const char* stream, uint64_t seq,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsErrCode jerr{};
    natsStatus s = js_EraseMsg(js, stream, seq, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to erase message %llu from stream '%s'",
            (unsigned long long)seq, stream);
        return -1;
    }
    return 0;
}

QoreNatsSubscription* QoreNatsJetStream::subscribeWithOptions(const char* subject,
        const QoreHashNode* opts, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsSubOptions subOpts;
    jsSubOptions_Init(&subOpts);
    NatsStringStorage strings;

    if (opts) {
        QoreValue v = opts->getKeyValue("stream");
        if (v.getType() == NT_STRING) {
            subOpts.Stream = strings.add(v);
        }

        v = opts->getKeyValue("consumer");
        if (v.getType() == NT_STRING) {
            subOpts.Consumer = strings.add(v);
        }

        v = opts->getKeyValue("queue");
        if (v.getType() == NT_STRING) {
            subOpts.Queue = strings.add(v);
        }

        v = opts->getKeyValue("manual_ack");
        if (v.getType() == NT_BOOLEAN) {
            subOpts.ManualAck = v.getAsBool();
        }

        v = opts->getKeyValue("ordered");
        if (v.getType() == NT_BOOLEAN) {
            subOpts.Ordered = v.getAsBool();
        }
    }

    natsSubscription* sub = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_SubscribeSync(&sub, js, subject, nullptr, &subOpts, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to subscribe to subject '%s' with options", subject);
        return nullptr;
    }
    return makeSubscription(sub, subject, subOpts.Stream,
        subOpts.Consumer ? subOpts.Consumer : subOpts.Queue);
}

QoreNatsSubscription* QoreNatsJetStream::pullSubscribeWithOptions(const char* subject,
        const char* durable, const QoreHashNode* opts, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsSubOptions subOpts;
    jsSubOptions_Init(&subOpts);
    subOpts.Config.Durable = durable;
    NatsStringStorage strings;

    if (opts) {
        QoreValue v = opts->getKeyValue("stream");
        if (v.getType() == NT_STRING) {
            subOpts.Stream = strings.add(v);
        }

        v = opts->getKeyValue("manual_ack");
        if (v.getType() == NT_BOOLEAN) {
            subOpts.ManualAck = v.getAsBool();
        }

        v = opts->getKeyValue("ordered");
        if (v.getType() == NT_BOOLEAN) {
            subOpts.Ordered = v.getAsBool();
        }
    }

    natsSubscription* sub = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_PullSubscribe(&sub, js, subject, durable, nullptr, &subOpts, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to pull subscribe to subject '%s' durable '%s' with options",
            subject, durable);
        return nullptr;
    }
    return makeSubscription(sub, subject, subOpts.Stream, durable);
}

QoreHashNode* QoreNatsJetStream::pauseConsumer(const char* stream, const char* consumer,
        int64 pause_until_epoch_ns, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    jsConsumerPauseResponse* cpr = nullptr;
    jsErrCode jerr{};
    natsStatus s = js_PauseConsumer(&cpr, js, stream, consumer,
        (uint64_t)pause_until_epoch_ns, nullptr, &jerr);
    if (s != NATS_OK) {
        nats_js_error(xsink, "NATS-JETSTREAM-ERROR", s, jerr,
            "failed to pause consumer '%s' on stream '%s'", consumer, stream);
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclNatsJSConsumerPauseResponse, xsink),
        xsink);
    if (*xsink) {
        jsConsumerPauseResponse_Destroy(cpr);
        return nullptr;
    }

    h->setKeyValue("paused", cpr->Paused, xsink);
    if (!*xsink && cpr->PauseUntil > 0) {
        int64 pause_us = cpr->PauseUntil / 1000;
        h->setKeyValue("pause_until", DateTimeNode::makeAbsolute(
            currentTZ(), pause_us / 1000000, (int)(pause_us % 1000000)), xsink);
    }
    if (!*xsink && cpr->PauseRemaining > 0) {
        h->setKeyValue("pause_remaining_ms", (int64)(cpr->PauseRemaining / 1000000LL), xsink);
    }
    jsConsumerPauseResponse_Destroy(cpr);

    if (*xsink) {
        return nullptr;
    }
    return h.release();
}

int QoreNatsJetStream::publishAsync(const char* subject, const void* data, int data_len,
        const QoreHashNode* pub_opts, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsPubOptions po;
    jsPubOptions_Init(&po);
    NatsStringStorage strings;

    if (pub_opts) {
        QoreValue v = pub_opts->getKeyValue("max_wait_ms");
        if (v.getType() == NT_INT) {
            po.MaxWait = v.getAsBigInt();
        }
        v = pub_opts->getKeyValue("msg_id");
        if (v.getType() == NT_STRING) {
            po.MsgId = strings.add(v);
        }
        v = pub_opts->getKeyValue("expect_stream");
        if (v.getType() == NT_STRING) {
            po.ExpectStream = strings.add(v);
        }
        v = pub_opts->getKeyValue("expect_last_msg_id");
        if (v.getType() == NT_STRING) {
            po.ExpectLastMsgId = strings.add(v);
        }
        v = pub_opts->getKeyValue("expect_last_seq");
        if (v.getType() == NT_INT) {
            po.ExpectLastSeq = (uint64_t)v.getAsBigInt();
        }
        v = pub_opts->getKeyValue("expect_last_subject_seq");
        if (v.getType() == NT_INT) {
            po.ExpectLastSubjectSeq = (uint64_t)v.getAsBigInt();
        }
        v = pub_opts->getKeyValue("expect_no_message");
        if (v.getType() == NT_BOOLEAN) {
            po.ExpectNoMessage = v.getAsBool();
        }
    }

    natsStatus s = js_PublishAsync(js, subject, data, data_len, pub_opts ? &po : nullptr);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to async publish to subject '%s'", subject);
        return -1;
    }
    return 0;
}

int QoreNatsJetStream::publishAsyncComplete(int64 timeout_ms, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-JETSTREAM-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    jsPubOptions po;
    jsPubOptions_Init(&po);
    if (timeout_ms > 0) {
        po.MaxWait = timeout_ms;
    }

    natsStatus s = js_PublishAsyncComplete(js, &po);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-JETSTREAM-ERROR", s,
            "failed to complete async publish");
        return -1;
    }
    return 0;
}

QoreNatsKVStore* QoreNatsJetStream::keyValue(const char* bucket, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-KV-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    kvStore* kv = nullptr;
    natsStatus s = js_KeyValue(&kv, js, bucket);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-KV-ERROR", s,
            "failed to open KV bucket '%s'", bucket);
        return nullptr;
    }
    return new QoreNatsKVStore(kv, max_message_size);
}

QoreNatsKVStore* QoreNatsJetStream::createKeyValue(const QoreHashNode* config,
        ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-KV-ERROR", "JetStream context is not valid");
        return nullptr;
    }
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }

    kvConfig kvc;
    memset(&kvc, 0, sizeof(kvc));
    NatsStringStorage strings;

    QoreValue v = config->getKeyValue("bucket");
    if (v.getType() == NT_STRING) {
        kvc.Bucket = strings.add(v);
    }

    v = config->getKeyValue("description");
    if (v.getType() == NT_STRING) {
        kvc.Description = strings.add(v);
    }

    v = config->getKeyValue("max_value_size");
    if (v.getType() == NT_INT) {
        kvc.MaxValueSize = (int32_t)v.getAsBigInt();
    }

    v = config->getKeyValue("history");
    if (v.getType() == NT_INT) {
        kvc.History = (int)v.getAsBigInt();
    }

    v = config->getKeyValue("ttl");
    if (v.getType() == NT_INT) {
        kvc.TTL = v.getAsBigInt() * 1000000LL;  // ms to ns
    }

    v = config->getKeyValue("max_bytes");
    if (v.getType() == NT_INT) {
        kvc.MaxBytes = v.getAsBigInt();
    }

    v = config->getKeyValue("storage");
    if (v.getType() == NT_INT) {
        kvc.StorageType = (jsStorageType)v.getAsBigInt();
    }

    v = config->getKeyValue("num_replicas");
    if (v.getType() == NT_INT) {
        kvc.Replicas = (int)v.getAsBigInt();
    }

    kvStore* kv = nullptr;
    natsStatus s = js_CreateKeyValue(&kv, js, &kvc);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-KV-ERROR", s, "failed to create KV bucket");
        return nullptr;
    }
    return new QoreNatsKVStore(kv, max_message_size);
}

int QoreNatsJetStream::deleteKeyValue(const char* bucket, ExceptionSink* xsink) {
    if (!js) {
        xsink->raiseException("NATS-KV-ERROR", "JetStream context is not valid");
        return -1;
    }
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    natsStatus s = js_DeleteKeyValue(js, bucket);
    if (s != NATS_OK) {
        nats_error(xsink, "NATS-KV-ERROR", s,
            "failed to delete KV bucket '%s'", bucket);
        return -1;
    }
    return 0;
}
