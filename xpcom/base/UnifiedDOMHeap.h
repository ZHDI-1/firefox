/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_UnifiedDOMHeap_h
#define mozilla_UnifiedDOMHeap_h

#include <cstddef>
#include <cstdint>
#include <vector>

#include "js/RootingAPI.h"
#include "js/TracingAPI.h"

namespace mozilla {

class UnifiedDOMHeap;

/**
 * Firefox ULTRA Unified Tracing GC — Gecko-Oilpan Foundation (Wave H, Point 10).
 *
 * Base class for unified-heap DOM/auxiliary objects traced directly in a single
 * pass by SpiderMonkey's JSTracer — eliminating 8-byte atomic refcounts,
 * Gray-bit marking, and the 3-phase GC -> CC -> GC collection lag for cyclic
 * JS <-> DOM object graphs.
 */
class UnifiedTraceableNode {
 public:
  UnifiedTraceableNode() = default;
  virtual ~UnifiedTraceableNode() = default;

  // Trace outgoing UnifiedTraceableNode* edges and JS::Heap<JSObject*> edges
  // directly into SpiderMonkey's unified mark pass.
  virtual void TraceUnified(UnifiedDOMHeap& aHeap, JSTracer* aTracer) = 0;
  virtual size_t UnifiedAllocSize() const { return sizeof(*this); }

  uint32_t UnifiedMarkEpoch() const { return mMarkEpoch; }
  bool IsUnifiedRooted() const { return mRootCount > 0; }

 private:
  friend class UnifiedDOMHeap;
  uint32_t mMarkEpoch = 0;
  uint32_t mAuxTraceEpoch = 0;
  uint32_t mRootCount = 0;
};

/**
 * Process-local Unified Tracing Heap integrated live with SpiderMonkey via
 * CycleCollectedJSRuntime::TraceBlackJS and CycleCollectedJSRuntime::OnGC.
 *
 * In every major SpiderMonkey GC:
 *   1. JSGC_BEGIN: advances mCurrentMarkEpoch.
 *   2. TraceBlackJS: marks all rooted UnifiedTraceableNodes and recursively
 *      traces both native UnifiedTraceableNode* edges and JS::Heap<JSObject*>
 *      wrapper/property edges directly into SpiderMonkey's black mark bitmap.
 *   3. JSGC_END: sweeps every unmarked UnifiedTraceableNode (including entire
 *      unreachable JS <-> DOM cycles!) in that SAME single GC pass — zero
 *      Cycle Collector cycles needed!
 */
class UnifiedDOMHeap {
 public:
  struct Stats {
    size_t mLiveNodes = 0;
    size_t mLiveBytes = 0;
    uint64_t mTotalAllocated = 0;
    uint64_t mTotalSwept = 0;
    uint64_t mSinglePassCollections = 0;
  };

  static UnifiedDOMHeap& GetMainThread();

  // Register a newly allocated UnifiedTraceableNode owned by this unified heap.
  template <typename T, typename... Args>
  T* New(Args&&... aArgs) {
    T* node = new T(std::forward<Args>(aArgs)...);
    RegisterNode(node);
    return node;
  }

  void AddRoot(UnifiedTraceableNode* aNode);
  void RemoveRoot(UnifiedTraceableNode* aNode);

  // Mark a native child edge during TraceUnified().
  void TraceEdge(UnifiedTraceableNode* aNode, JSTracer* aTracer);

  // Mark a JS edge owned by a unified node directly into SpiderMonkey's tracer.
  void TraceJSEdge(JS::Heap<JSObject*>* aEdge, const char* aName,
                   JSTracer* aTracer);

  // Hooked live from CycleCollectedJSRuntime::OnGC / TraceBlackJS.
  void OnGCBegin();
  void TraceFromSpiderMonkey(JSTracer* aTracer);
  void OnGCEnd();

  Stats GetStats() const;

 private:
  UnifiedDOMHeap();
  ~UnifiedDOMHeap();

  void RegisterNode(UnifiedTraceableNode* aNode);
  void MarkNativeSubgraph(UnifiedTraceableNode* aNode);

  std::vector<UnifiedTraceableNode*> mNodes;
  uint32_t mCurrentMarkEpoch = 1;
  uint32_t mCurrentAuxEpoch = 1;
  bool mGCActive = false;
  bool mTracedThisGC = false;
  bool mTracingForMajorMark = false;
  uint64_t mTotalAllocated = 0;
  uint64_t mTotalSwept = 0;
  uint64_t mSinglePassCollections = 0;
};

}  // namespace mozilla

#endif  // mozilla_UnifiedDOMHeap_h
