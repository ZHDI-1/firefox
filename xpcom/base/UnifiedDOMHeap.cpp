/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/UnifiedDOMHeap.h"

#include "mozilla/StaticPtr.h"
#include "nsIMemoryReporter.h"
#include "nsThreadUtils.h"

namespace mozilla {

namespace {

class UnifiedDOMHeapReporter final : public nsIMemoryReporter {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD CollectReports(nsIHandleReportCallback* aHandleReport,
                            nsISupports* aData, bool aAnonymize) override {
    auto stats = UnifiedDOMHeap::GetMainThread().GetStats();
    MOZ_COLLECT_REPORT(
        "explicit/unified-dom-heap", KIND_HEAP, UNITS_BYTES,
        int64_t(stats.mLiveBytes),
        "Single-pass SpiderMonkey-traced Gecko-Oilpan Unified DOM Heap "
        "(zero refcounts, zero Gray-bit, single-GC cycle reclamation).");
    return NS_OK;
  }

 private:
  ~UnifiedDOMHeapReporter() = default;
};

NS_IMPL_ISUPPORTS(UnifiedDOMHeapReporter, nsIMemoryReporter)

static StaticRefPtr<UnifiedDOMHeapReporter> sUnifiedReporter;
static bool sUnifiedReporterRegistered = false;

}  // namespace

/* static */
UnifiedDOMHeap& UnifiedDOMHeap::GetMainThread() {
  static UnifiedDOMHeap sHeap;
  if (!sUnifiedReporterRegistered && NS_IsMainThread()) {
    sUnifiedReporterRegistered = true;
    sUnifiedReporter = new UnifiedDOMHeapReporter();
    RegisterWeakMemoryReporter(sUnifiedReporter);
  }
  return sHeap;
}

UnifiedDOMHeap::UnifiedDOMHeap() = default;

UnifiedDOMHeap::~UnifiedDOMHeap() {
  for (UnifiedTraceableNode* node : mNodes) {
    delete node;
  }
  mNodes.clear();
}

void UnifiedDOMHeap::RegisterNode(UnifiedTraceableNode* aNode) {
  if (!aNode) {
    return;
  }
  // Allocate black during an active GC slice so newly-created nodes survive.
  aNode->mMarkEpoch = mGCActive ? mCurrentMarkEpoch : 0;
  mNodes.push_back(aNode);
  ++mTotalAllocated;
}

void UnifiedDOMHeap::AddRoot(UnifiedTraceableNode* aNode) {
  if (aNode) {
    ++aNode->mRootCount;
    if (mGCActive) {
      // Incremental GC write barrier: ensure newly rooted subgraph survives.
      MarkNativeSubgraph(aNode);
    }
  }
}

void UnifiedDOMHeap::MarkNativeSubgraph(UnifiedTraceableNode* aNode) {
  if (!aNode || aNode->mMarkEpoch == mCurrentMarkEpoch) {
    return;
  }
  aNode->mMarkEpoch = mCurrentMarkEpoch;
  // Trace native edges without a JSTracer (JS edges skipped when aTracer==null).
  bool prevMode = mTracingForMajorMark;
  mTracingForMajorMark = true;
  aNode->TraceUnified(*this, nullptr);
  mTracingForMajorMark = prevMode;
}

void UnifiedDOMHeap::RemoveRoot(UnifiedTraceableNode* aNode) {
  if (aNode && aNode->mRootCount > 0) {
    --aNode->mRootCount;
  }
}

void UnifiedDOMHeap::TraceEdge(UnifiedTraceableNode* aNode, JSTracer* aTracer) {
  if (!aNode) {
    return;
  }
  if (mTracingForMajorMark) {
    if (aNode->mMarkEpoch == mCurrentMarkEpoch) {
      return;
    }
    aNode->mMarkEpoch = mCurrentMarkEpoch;
  } else {
    if (aNode->mAuxTraceEpoch == mCurrentAuxEpoch) {
      return;
    }
    aNode->mAuxTraceEpoch = mCurrentAuxEpoch;
  }
  aNode->TraceUnified(*this, aTracer);
}

void UnifiedDOMHeap::TraceJSEdge(JS::Heap<JSObject*>* aEdge, const char* aName,
                                 JSTracer* aTracer) {
  if (aTracer && aEdge && *aEdge) {
    JS::TraceEdge(aTracer, aEdge, aName);
  }
}

void UnifiedDOMHeap::OnGCBegin() {
  mTracedThisGC = false;
  if (mNodes.empty()) {
    mGCActive = false;
    return;
  }
  ++mCurrentMarkEpoch;
  if (mCurrentMarkEpoch == 0) {
    for (UnifiedTraceableNode* node : mNodes) {
      node->mMarkEpoch = 0;
    }
    mCurrentMarkEpoch = 1;
  }
  mGCActive = true;
}

void UnifiedDOMHeap::TraceFromSpiderMonkey(JSTracer* aTracer) {
  if (!aTracer || mNodes.empty()) {
    return;
  }
  const bool isMajorMark = mGCActive && aTracer->isMarkingTracer();
  if (isMajorMark) {
    mTracedThisGC = true;
  } else {
    ++mCurrentAuxEpoch;
    if (mCurrentAuxEpoch == 0) {
      for (UnifiedTraceableNode* node : mNodes) {
        node->mAuxTraceEpoch = 0;
      }
      mCurrentAuxEpoch = 1;
    }
  }
  mTracingForMajorMark = isMajorMark;
  for (UnifiedTraceableNode* node : mNodes) {
    if (node && node->mRootCount > 0) {
      TraceEdge(node, aTracer);
    }
  }
  mTracingForMajorMark = false;
}

void UnifiedDOMHeap::OnGCEnd() {
  if (!mGCActive) {
    return;
  }
  mGCActive = false;
  if (!mTracedThisGC) {
    // No full root-marking pass occurred (e.g. empty/aborted/zone-local GC).
    // Never sweep untraced unified nodes!
    return;
  }
  mTracedThisGC = false;
  ++mSinglePassCollections;

  size_t writeIdx = 0;
  for (size_t i = 0; i < mNodes.size(); ++i) {
    UnifiedTraceableNode* node = mNodes[i];
    if (node->mMarkEpoch == mCurrentMarkEpoch || node->mRootCount > 0) {
      mNodes[writeIdx++] = node;
    } else {
      delete node;
      ++mTotalSwept;
    }
  }
  mNodes.resize(writeIdx);
}

UnifiedDOMHeap::Stats UnifiedDOMHeap::GetStats() const {
  Stats s;
  s.mLiveNodes = mNodes.size();
  for (const UnifiedTraceableNode* node : mNodes) {
    s.mLiveBytes += node->UnifiedAllocSize();
  }
  s.mTotalAllocated = mTotalAllocated;
  s.mTotalSwept = mTotalSwept;
  s.mSinglePassCollections = mSinglePassCollections;
  return s;
}

}  // namespace mozilla
