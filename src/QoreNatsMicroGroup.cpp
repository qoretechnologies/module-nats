/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreNatsMicroGroup.cpp QoreNatsMicroGroup implementation */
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

#include "QoreNatsMicroGroup.h"

QoreNatsMicroGroup::QoreNatsMicroGroup(microGroup* g, QoreNatsMicroService* svc)
    : group(g), svc(svc) {
    // the group keeps its service, which owns the microGroup
    svc->ref();
}

QoreNatsMicroGroup::~QoreNatsMicroGroup() {
    // microGroup is owned by the microService; we do NOT destroy it
    svc->deref();
}

QoreNatsMicroGroup* QoreNatsMicroGroup::addGroup(const char* prefix,
        ExceptionSink* xsink) {
    // the group belongs to the service, which checks that it is still available
    return svc->addSubGroup(group, prefix, xsink);
}

int QoreNatsMicroGroup::addEndpoint(const QoreHashNode* config,
        QoreProgram* pgm, ExceptionSink* xsink) {
    // the group belongs to the service, which checks that it is still available
    return svc->addGroupEndpoint(group, config, pgm, xsink);
}
