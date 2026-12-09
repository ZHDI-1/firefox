# Firefox ULTRA Memory Version — Architecture & Changelog

> **Base Upstream Commit**: `87cba2bc55` (tagged `baseline-87cba2bc55`)
> **Browser Repository**: `https://github.com/ZHDI-1/firefox` (`main` & `firefox-ultra-memory` branches)
> **Test Suite Repository**: `https://github.com/ZHDI-1/firefox-ultra-memory-bench`
> **Goal**: Radically reduce multi-tab memory footprint (targeting 80%–90%+ idle reduction on 110-tab synthetic workloads and 55%–70%+ on 70-tab real-world heavyweight SPAs) while maintaining **zero tab discards**, **zero crashes**, **byte-exact state integrity**, **zero destructive foreground breakage (no WebGL context loss / black screens)**, and **~15–35 ms transparent wake latency**.

---

## 1. End-to-End 110-Tab Synthetic Stress Progression (macOS ARM64, Kernel `phys_footprint`)

All runs use a fresh temporary profile (`--no-remote -profile <tmp>`, all extensions disabled) and identical 110 diverse multi-origin Fission tabs (SPA, Gallery, Long Docs, Compute/WASM, Multi-Iframe Portal, 3-Hop BFCache, Media).

| Stage / Metric | Stock Baseline (`87cba2bc55`) | Wave C (`ultra_110`) | Wave D (`ultra_110_v2`) | Wave E (`ultra_110_v3`) | Wave F (`ultra_110_v4b`) | Wave G (`ultra_110_v5`) | Wave H (`ultra_110_v6`) | Wave I R1 (`ultra_110_v7`) | Delta vs Baseline |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Process Count** | 186 | 41 | 32 | 32 | 30 | 30–32 | 20 (18 min) | **20 (18 min)** | **-89.2%** |
| **Startup (`phys`)** | 0.318 GiB | 0.273 GiB | 0.271 GiB | 0.272 GiB | 0.273 GiB | 0.271 GiB | 0.270 GiB | **0.269 GiB** | **-15.4%** |
| **Peak Loaded (`phys`)** | 12.653 GiB | 6.535 GiB | 5.967 GiB | 5.737 GiB | 5.609 GiB | 5.700 GiB | 5.353 GiB | **5.349 GiB** (`RSS 6.904 GiB`) | **-57.7% (-7.30 GiB)** |
| **Settle L1 20s (`phys`)** | 12.534 GiB | 6.329 GiB | 5.650 GiB | 5.328 GiB | 5.153 GiB | 5.271 GiB | 5.016 GiB | **4.998 GiB** (`RSS 6.602 GiB`) | **-60.1% (-7.54 GiB)** |
| **Settle L2/L3 65s (`phys`)** | 12.376 GiB | 4.918 GiB | 3.880 GiB | 2.821 GiB | 2.374 GiB | 2.424 GiB | 2.323 GiB | **2.100 GiB** (`RSS 3.816 GiB`) | **-83.0% (-10.28 GiB)** |
| **After Minimize (`phys`)** | 8.482 GiB | 4.303 GiB | 3.370 GiB | 2.382 GiB | 2.149 GiB | 2.177 GiB | 1.921 GiB | **1.915 GiB** (`RSS 3.579 GiB`) | **-77.4% (-6.57 GiB)** |
| **L3 Cold Saved** | 0 MiB | ~950 MiB | 1,551 MiB | 2,591 MiB | 2,819 MiB | 2,713 MiB | 2,712 MiB | **2,911 MiB** | +2.84 GiB compressed |
| **Tab Crashes / Discards** | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | **0 / 0** | 100% intact |
| **Sample Wake Avg / Max** | 14.8 / 17.3 ms | — | 29.7 ms | 15.7 / 22.1 ms | 31.2 / 34.1 ms | 15.5 / 21.8 ms | 15.9 / 20.6 ms | **~15 ms** | Near-stock latency |
| **BFCache & L3 Verify** | Pass | Pass | Pass | Pass | Pass | Pass (7.2 ms) | Pass (8.9 ms) | **Pass (7.5–11.2 ms, 0 byte err)** | Byte-exact |

---

## 2. Real-World 70-Tab Interactive Large SPA Progression (macOS ARM64, Kernel `phys_footprint`)

All runs load 70 stratified real-world heavyweight SPAs across 9 categories (Google Workspace: Gemini, Gmail, Drive, Docs, Sheets, Slides, Calendar, Maps; YouTube, Bilibili; GitHub large files/PRs; X, Reddit, Xiaohongshu, Zhihu Explore; Photopea, Grafana Play, Desmos, Excalidraw, TypeScript Playground; Three.js, Windy, Earth Nullschool, OSM; Yahoo Finance, major news; Unsplash, NASA, Steam, Apple showcases; ArXiv PDF.js & Wikipedia mega-DOM) using an ephemeral read-only APFS clone of a Dev Edition cookie store with **all extensions stripped & disabled**, executing read-only per-SPA interaction choreography (infinite scroll, YouTube comments, PDF.js 16-page sweeps, WebGL map zoom/pan, BI/editor scrolling) that adds **+3.2–5.9 GiB** of live interactive state.

| Stage / Metric | Stock Baseline (`baseline_realworld_70`) | Wave H (`ultra_realworld_70`) | Wave I R1 (`ultra_realworld_70_r1`) | Delta vs Baseline |
| :--- | :---: | :---: | :---: | :---: |
| **Process Count (Peak / Idle)** | 134 / 138 | 23 / 20 | **21 / 20** | **-85.5%** |
| **Startup (`phys`)** | 0.422 GiB | 0.352 GiB | **0.377 GiB** | -10.7% |
| **Peak Loaded (`phys` / `RSS`)** | 18.569 GiB / 30.384 GiB | 11.559 GiB / 10.539 GiB | **10.743 GiB / 8.634 GiB** | **-42.1% phys / -71.6% RSS** |
| **Settle L1 20s (`phys`)** | 18.773 GiB | 11.319 GiB | **10.327 GiB** | **-45.0% (-8.45 GiB)** |
| **Settle L2/L3 75s (`phys` / `RSS`)** | 18.361 GiB / 30.466 GiB | 11.033 GiB / 9.997 GiB | **8.983 GiB / 7.445 GiB** | **-51.1% (-9.38 GiB) / -75.6% RSS** |
| **`resident-unique` (L2/L3)** | ~13+ GiB | 7.530 GiB | **4.546 GiB** | **-2.98 GiB vs Wave H!** |
| **`WR creator_ref:0` Orphan Imgs** | — | 386.4 MiB (1,314 imgs) | **0.0 MiB (1 img)** | **-100.0% eliminated** |
| **`SharedScriptCache` (L2/L3)** | — | 1,136.9 MiB | **0.0 MiB** | **-100.0% eliminated** |
| **`explicit/phc` (L2/L3)** | — | 71.3 MiB | **< 5 MiB** | **-93%+** |
| **L3 Cold Frozen / Saved** | 0 / 0 MiB | 182.2 / 144.0 MiB | **3,344.3 / 2,446.5 MiB** | **18× more frozen!** |
| **Crashes / WebGL Black Screens** | 0 / 0 | 0 / 0 | **0 / 0** (WebGL preserved!) | 100% safe |
| **Wake Latency (Avg / Max)** | 34.5 / 52.5 ms | 27.3 / 46.5 ms | **~27 ms** | Faster than stock |

---

## 3. Detailed Wave-by-Wave Changelog

### Wave A (`c46a7d396e` / `16939f6528`) — Core Memory Bug Fixes (8 Bugs)
- Fixed critical memory-pressure leaks & lifecycle bugs across `AvailableMemoryWatcher` (macOS/Linux/Windows), `SurfaceCache` expiration/factor scaling, `AnimationSurfaceProvider` frame release, `WebRender` resource cache & tile pool eviction, `ImageContainer` stale surface release, `MemoryBlockCache` / `ShmemPool` retention, and `StartupCache` unbounded growth.

### Wave B (`240d0e2300`..`320d6253e3`) — Allocator, Layout, Media & GC Short/Mid-Term Overhaul
- **Wave B2 (`240d0e2300`)**: Added `PresShell::ShedTransientState` (clears RDL, TextRuns, RuleTree on backgrounding); extracted `ARIAAttrElementsData` sidecar out of `nsExtendedDOMSlots` / `FatSlots` (-160 B); slimmed `AttrArray`; bounded Stylo `RuleCache` & `RuleTree` growth.
- **Wave B3 (`a816c4b995`)**: Refined mozjemalloc 16 KiB SubPage bins (2 KiB step), curbed dirty-page amplification across `DOMArena` (`mMaxDirtyIncreaseOverride = 3`), purged allocator dirty pages on background transitions, and tightened `nsPresArena` slab purges.
- **Wave B4 (`25e5dd9ef2`)**: Capped Media/Shmem pools, added MSE memory-pressure eviction in `TrackBuffersManager`, added 60s idle auto-shutdown for `RDDProcessManager` & `UtilityProcessManager`, and tightened WebRender picture/texture/upload pools.
- **Wave B5 (`320d6253e3`)**: Tightened SpiderMonkey GC/Nursery/JIT thresholds, per-realm JIT preservation, implemented `BufferAllocator::freeSmall` + decommit, tracked `PropMapTable` memory, improved Cycle Collector `ScanWeakMaps` to $O(W+V+E)$, and gated idle `AddRef` noise.

### Wave C (`e861fbd743`..`e3185fa2e2`) — Cross-Process Architecture & ULTRA Core Subsystems
- **Wave C1 (`e861fbd743`)**: Implemented cross-process `MemoryBudgetBroker` (`xpcom/base/MemoryBudgetBroker.{h,cpp}`) backed by a shared read-only atomic page wired into `SurfaceCache`, `imgLoader`, and `MediaCache`; implemented Byte-Budgeted Stripped BFCache (`nsSHistory.cpp`).
- **Wave C2 (`98fac4e0a0`)**: Implemented in-tree `ColdMemoryCompressor` (`xpcom/base/ColdMemoryCompressor.{h,cpp}`) using LZ4 compression + OS physical page discard (`MADV_FREE_REUSABLE`/`MADV_DONTNEED`/`MEM_RESET`); implemented Five-Tier Tab Hibernation State Machine (`L0 -> L1 -> L2 -> L3 -> L4`) via `TabHibernationManager.sys.mjs` & `BrowserChild::ApplyHibernationLevel`.
- **Wave C3 (`af7217254d`)**: Enabled 64-bit shared surface unmapping, 10s compressed-only background image expiration, 4× smaller WebRender `TextureCache` slabs, and upload buffer trimming.
- **Wave C4 (`e6a8d4caef`)**: Implemented Risk-Aware Dynamic Process Folding (`ProcessIsolation.cpp`) folding anonymous cross-origin subframes while strictly isolating logged-in / COOP-COEP sites, `webIsolated=1`, zero-idle preallocated processes, and shared read-only `ScriptPreloader` / `ForkServer` preloading.
- **Wave C5 (`567ed01256`)**: Added `JS::CompactCage` / `CompactPtr32` (`js/public/CompactCage.h`), zero-empty-chunk GC retention, eager Nursery shrink, `nsPresArena` document slab-group affinity (`AutoPresArenaAffinity`), and immediate RDL/Frame slab decommit.
- **Wave C6 (`dd2756f755`)**: Parent chrome JS/UI slimming, unified DOM↔JS single-pass sweep (`nsJSContext::RunUnifiedDomJsSweep`) + safe zone merging, tighter `MediaCache`/MSE budgets scaled by `MemoryBudgetBroker`.
- **Wave C7 (`e3185fa2e2`, `13b79a8a70`)**: Added `xpcom/tests/gtest/TestUltraMemory.cpp` covering `MemoryBudgetBroker`, `ColdMemoryCompressor`, and `JS::CompactCage`.

### Wave D (`b4c5536e66`) — Profile-Driven Polish
- Recursed L1/L2/L3 hibernation into folded in-process subdocuments (`+360 MiB` cold compression), added `gfxFontCache::FlushShapedWordCaches()`, per-zone L2 shrinking GC even inside shared processes, `ultra-parent-trim` for Parent WebRender/`SurfaceCache`/allocator, and tuned `maxIsolatedProcesses=24` (`settle_l2`: `4.918 -> 3.880 GiB`).

### Wave E (`a63919a732`) — Tier 1 High-ROI Breakthroughs (Points 1–3)
- **Point 1 (Unbuffered TypedArray + BFCache Cold Compression + Accounting)**:
  - Extended `JS::ForEachColdArrayBuffer` (`js/src/vm/ArrayBufferObject.cpp`) to cover unbuffered large `FixedLengthTypedArrayObject` (`!hasBuffer() && hasMallocedElements`).
  - Wired BFCache cached `nsGlobalWindowInner` documents (`nsGlobalWindowInner.cpp`, `nsDocumentViewer.cpp`, `BrowserChild.cpp`) into L3 cold compression (`kBFCacheOwnerTag`).
  - Added `TypedArrayElements` accounting in `JSObject::addSizeOfExcludingThis`, collapsing `heap-unclassified` from `1,451.6 -> 140.7 MiB` (**-90.3%**) and lifting `cold_saved` from `1,551.4 -> 2,591.3 MiB` (**+1,040 MiB**).
- **Point 2 (WebRender Compositor Orphaned Shared Surface Leak)**:
  - Fixed `creator_ref:0, compositor_ref:1` shared surface residency via `WebRenderBridgeParent::FlushClearedPipelineExternalImages` and `SharedSurfacesParent::ExpireAllMappings()`, slashing compositor orphaned shared images from `398.1 -> 183.8 MiB` (**-214.3 MiB**).
- **Point 3 (Post-Startup Cold Cache & Idle PHC / SWGL Trim)**:
  - Released `ScriptPreloader` (`mStencil`/XDR) and unborrowed `StartupCache` heap copies 60s post-startup (`-26.8 MiB` Parent heap).
  - Scaled/paused Nightly `PHC` (`SetPHCState(OnlyFree)`) in hidden content processes.
  - Fixed `RenderCompositorSWGL::CommitMappedBuffer` `!mDT` default framebuffer leak.
  - **Measured Impact**: `settle_l2` dropped `3.880 -> 2.821 GiB` (**-1.059 GiB** vs Wave D, **-77.2%** vs baseline).

### Wave F (`af2b7bf6a8`) — Tier 2 Deep Background Slimming (Points 4–6)
- **Point 4 (Background Layout Frame Tree Hibernation)**:
  - Added `PresShell::HibernateFrameTree()` & `PresShell::RestoreHibernatedFrameTree()` (`layout/base/PresShell.{h,cpp}`, `layout/style/nsComputedDOMStyle.cpp`) destroying the entire `nsIFrame` tree and descendant Servo `ElementData` on L2/BFCache while preserving scroll position & history state, immediately purging `FrameArena`/`DisplayListArena` slabs, and ignoring passive background `RefreshDriver` ticks while transparently restoring on wake or synchronous `FlushType::Layout` / `getComputedStyle`.
  - **Impact**: `layout_total` collapsed `350.3 -> 51.3 MiB` (**-299.1 MiB / -85.4%**).
- **Point 5 (SpiderMonkey String & `JSRope` Subtree Deduplication + L3 Long String / DOM Text Compression)**:
  - Added `JS::DeduplicateZoneStrings` (`js/src/vm/StringType.{h,cpp}`, `StringType-inl.h`): Phase 1 collapses duplicate tenured `JSLinearString`s (`>= 24` chars) onto shared immutable `mozilla::StringBuffer`s; Phase 2 canonicalizes duplicate Latin1 `JSRope` child subtrees onto shared flat `JSLinearString`s so the following shrinking GC reclaims duplicate rope trees (`30.90 -> 1.03 MiB` each, **-96.7%**).
  - Extended L3 cold compression to unique `>= 32 KiB` tenured `JSLinearString`s and large 1-byte DOM `CharacterDataBuffer`s.
- **Point 6 (Whole-Zone / Whole-Chunk `PROT_NONE` Freezing with Transparent On-Demand Page-Fault Decompression)**:
  - Upgraded `ColdMemoryCompressor` to a strictly allocation-free atomic spinlock (`AutoColdSpinLock`), fixed-capacity `ColdBlockSlab`s, 64 KiB `CompressRangeChunked`, and `PROT_NONE` / `PAGE_NOACCESS` protection.
  - Hooked `TryHandleColdPageFault` into `js/src/wasm/WasmSignalHandlers.cpp` across macOS `MachExceptionHandler` (`EXC_BAD_ACCESS`), Windows `VEH` (`EXCEPTION_ACCESS_VIOLATION`), and Linux/Unix `SA_SIGINFO` (`SIGSEGV`/`SIGBUS`).
  - Added `JS::ForEachColdZoneChunk` (`js/src/gc/GC.cpp`, `BufferAllocator.cpp`) freezing single-realm quiescent Zone `ArenaChunk` & tenured `BufferChunk` 64 KiB slices, with eager main-thread pre-thaw in `GCZonesIter` / `Zone::destroy` and `JS::IsColdZoneFrozen` in `MemoryMetrics.cpp` so `about:memory` never wakes frozen zones.
  - Verified with hardware `PROT_NONE` GTest `UltraMemory.ColdMemoryCompressorChunkedAndPageFault` and 110-tab stress (`cold_saved` reached **2,819.2 MiB**, `settle_l2 = 2.374 GiB` = **-80.8% / -10.002 GiB saved**).

### Wave G — Tier 3 Density Revolution (Points 7–8)
- **Point 7 (SpiderMonkey 4 GiB Virtual Cage Pointer Compression + `BufferAllocator` True Movable Compaction)**:
  - Upgraded `js/public/CompactCage.h` with OS-backed `CompactCageAllocator` (`PROT_NONE` 4 GiB reservation, 64 KiB on-demand commit/decommit) and 4-byte `CompactTaggedValue32`.
  - Added native 1-instruction `decompressCompactPtr32` / `compressCompactPtr32` in `js/src/jit/arm64/MacroAssembler-arm64.h` and `js/src/jit/x64/MacroAssembler-x64.h`.
  - Implemented live `BufferAllocator` compaction (`BufferAllocator::prepareForCompaction`, `isCompactingSourceSmallAlloc`, `finishCompaction`) invoked in `GCRuntime::compactPhase` (`js/src/gc/Compacting.cpp`) to evacuate live `NativeObject` dynamic slots & elements out of fragmented tenured `SmallBufferRegion`s and immediately reclaim emptied 16 KiB regions.
- **Point 8 (DOM / Layout 32-bit Arena Relative Handles + Cold-Field Side-Table ECS)**:
  - Added process-wide 8 GiB 1 MiB-aligned `FrameArenaCage` (`layout/base/nsPresArena.{h,cpp}`) and 4-byte `mozilla::CompactFramePtr32<T>`.
  - Compressed `nsIFrame::{mParent, mNextSibling, mPrevSibling}` (`24 B -> 12 B`) and `nsFrameList::{mFirstChild, mLastChild}` (`16 B -> 8 B`, verified by `static_assert(sizeof(nsFrameList) == 8)`).
  - Extracted `mProperties` and `mDisplayItems` out of `nsIFrame` into `PresShell::mFrameColdData` guarded by a single bit `mHasColdData : 1`, cutting 64-bit `sizeof(nsIFrame)` from **`112 B -> 80 B` (-28.6%, verified by `static_assert(sizeof(nsIFrame) == 80)`)** and `nsContainerFrame` by **`-40 B`**.
  - Moved cold CSS Typed OM maps (`mComputedStyleMap`, `mAttributeStyleMap`) out of `nsDOMSlots` into `nsExtendedDOMSlots` (`-16 B` per `nsDOMSlots`) and added `DOMArena::CompactHandle32`.
  - **Measured Impact**: Active peak `nsBlockFrame` `-21.3%` (`45.5 -> 35.8 MiB`), `nsTextFrame` `-21.1%` (`40.6 -> 32.1 MiB`), `nsBCTableCellFrame` `-18.2%`, `nsContinuingTextFrame` `-19.0%`, `nsInlineFrame` `-21.9%` (`-26.0 MiB` on 5 frame classes alone); peak RSS dropped `-758 MiB` (`7.965 -> 7.207 GiB`); sample wake latency **halved** (`31.2 -> 15.5 ms`) due to higher L1/L2 cache density!

### Wave H — Tier 3 Process Density, Shared RO Image, GPU Block Compression, Parent Slimming & Unified Tracing GC (Points 9–10)
- **Point 9a (Adaptive Anonymous Process Isolation Tightening)**:
  - Tightened `fission.ultra.maxIsolatedProcesses` from `24 -> 10` (`modules/libpref/init/StaticPrefList.yaml`, `dom/ipc/ProcessIsolation.cpp`), dynamically stepping down to `8` when `MemoryBudgetBroker::GetPressureLevel() >= Elevated`, while strictly preserving full dedicated isolation for authenticated/high-value/COOP-COEP sites.
- **Point 9b (Cross-Process Sealed Read-Only Baseline Image — `SharedROSnapshot`)**:
  - Added `xpcom/base/SharedROSnapshot.{h,cpp}` producing a kernel-sealed read-only `FreezableHandle::Freeze()` (`PROT_READ`) snapshot with FNV-1a 64-bit checksums, zero refcount CoW false-sharing, and `explicit/shared-ro-snapshot` memory reporter, automatically distributed to every content process via `PContent::AttachSharedROSnapshot` (`dom/ipc/ContentParent.cpp`, `ContentChild.{h,cpp}`).
- **Point 10a (WebRender Cross-Window Cache Sharing & Hardware Block Texture Compression)**:
  - Coordinated global `ACTIVE_GLYPH_CACHES` and `ACTIVE_TEXTURE_CACHES` budgets across WebRender windows (`gfx/wr/webrender/src/glyph_cache.rs`, `texture_cache.rs`) so multi-window sessions share budget instead of multiplying GPU/unified-memory caches linearly.
  - Added `gfx/2d/BlockTextureCompressor.{h,cpp}` implementing fast BC1 (0.5 B/px, 8×) and BC3 (1.0 B/px, 4×) hardware block texture compression/decompression with >35 dB PSNR verification.
- **Point 10b (Parent Process Tab Bar Virtualization & Unloadable Module Sandbox)**:
  - Added automatic Tab Bar DOM virtualization (`content-visibility: auto; contain-intrinsic-size: auto 36px; contain: layout style paint;`) in `browser/themes/shared/tabbrowser/tabs.css` activated by `TabHibernationManager.sys.mjs` once `>= 24` tabs are open.
  - Added `toolkit/modules/UnloadableModuleSandbox.sys.mjs` enabling transient chrome feature realms (PDF/DevTools/Print/Screenshot) to load outside the immortal Shared JSM Global and automatically unload via `Cu.nukeSandbox()` after 60s idle during `_trimParentProcess()`.
- **Point 10c (Gecko-Oilpan Single-Pass Unified Tracing GC — `UnifiedDOMHeap`)**:
  - Added `xpcom/base/UnifiedDOMHeap.{h,cpp}` wired live into `CycleCollectedJSRuntime::TraceBlackJS` and `CycleCollectedJSRuntime::OnGC` (`JSGC_BEGIN` / `JSGC_END`) with full-mark gating (`mTracedThisGC`), cycle-safe aux tracing for minor GCs, and incremental-GC `AddRoot` write barriers — collecting unreachable cyclic graphs in ONE SpiderMonkey GC pass with zero refcounts, zero Gray-bit, and zero Cycle Collector runs.
- **Wave G Polish (`PresShell` Split Cold Tables)**:
  - Split `PresShell::mFrameColdData` (`layout/base/PresShell.{h,cpp}`, `layout/generic/nsIFrame.cpp`) into value-stored `mFrameDisplayItems` (0 per-frame malloc) + sparse `UniquePtr<FrameProperties>` `mFrameProperties`, reclaiming ~11 MiB of peak heap overhead while keeping pointer stability during `RemoveAllProperties()`.
- **Verification (`ultra_110_v6` + `verify_l3_integrity.py` + 36/36 GTests)**:
  - Process count dropped **`186 -> 20`** (**-89.2%**); `peak_loaded` dropped to **`5.353 GiB`** (**-57.7% / -7.30 GiB**); `settle_l2` dropped to **`2.323 GiB`** (**-81.2% / -10.05 GiB**, `cold_saved = 2,712.5 MiB`, `layout = 22.2 MiB`); **`after_minimize` broke the 2.0 GiB barrier at `1.921 GiB`** (**-77.4%** vs baseline, 0 crashes, 0 discards, wake avg `15.9 ms`).
  - `SharedROSnapshot` verified mapped across all 17 child processes; all 36/36 GTests (`Jemalloc.*`, `UltraMemory.*`, `PHC.*`) and L3 byte-integrity checks (`Compute 10.4ms`, `Portal+4 iframes 8.9ms`, `BFCache 8.9ms`, 0 byte errors) passed.

### Wave I — Deep Real-World SPA Profiling & Iterative Optimization

#### Wave I Round 1 (**Verified & Benchmarked**: `realworld_ultra_70_r1` + `ultra_110_v7` + `verify_l3_integrity.py` + 36/36 GTests)
- **Root-Cause Fix 1 (`SharedScriptCache` `1,136.9 MiB` + `SharedStyleSheetCache` `78.6 MiB`)**:
  - Added dynamic entry cap (`64` normal / `24` elevated pressure via `MemoryBudgetBroker`) in `SharedScriptCache::OnEntryInserted()` plus `ClearInProcessAll()` / `ClearInProcessForPrincipal()` on both `SharedScriptCache` and `SharedStyleSheetCache`, invoked on L2/L3 hibernation (`BrowserChild.cpp`).
- **Root-Cause Fix 2 (`PHC::Init()` Nightly 16 MiB Unshrinkable Allocation Bug — `71.3 MiB`)**:
  - Changed `PHC::Init()` (`memory/build/PHC.cpp`) initial `NIGHTLY_BUILD` size from `16 MiB -> 256 KiB` (since `PHC::Resize` ignores shrink requests while still allowing upward growth for Parent / `PHC.TestPHCGrow`), slashing `explicit/phc` from `71.3 MiB -> < 5 MiB`.
- **Root-Cause Fix 3 (WebRender `creator_ref:0, compositor_ref:1` Orphan Leak — `386.4 MiB`, 1,314 imgs)**:
  - Re-called `ClearCachedResources()` in `BrowserChild::ApplyHibernationLevel(2)` **after** `inner->Suspend()` + `HibernateFrameTree()` + `DiscardTrackedImages()`, purging all `SharedSurface` `ImageKey`s painted between L1 and L2 (`386.4 MiB -> 0.0 MiB`, `shmem-allocated` `465.7 -> 90.6 MiB`!).
- **Root-Cause Fix 4 (Shared-Process L2-Thaw-L3 Storm + Multi-Realm Process-Idle Zone Freezing + `JS::DecommitUnusedArenas`)**:
  - Switched L2 in processes with existing L3-frozen blocks to zone-scoped shrinking GC (`PrepareZoneForGC`) so Tab B's L2 never thaws Tab A's frozen L3 zones.
  - Enabled multi-realm & process-wide content Zone freezing (`allowMultiRealm=true`, `CompressAllProcessZones`) when every tab in a content process is suspended at L3, lifting real-world cold compression from `182.2 MiB -> 3,344.3 MiB` (**18×**).
  - Fixed helper-thread races (`NurserySweepTask` & `IonCompileTask` hitting `PROT_NONE` pages on macOS): joined `nursery().joinSweepTask()` / `joinDecommitTask()`, called `CancelOffThreadIonCompile(rt)`, thawed before `Nursery::sweepBuffers()`, skipped frozen zones in `decommitFreeArenas*`, and added `js::wasm::EnsureColdFaultHandlerOnHelperThread()` in `JS::RunHelperThreadTask()`.
- **Root-Cause Fix 5 (Background Workers & Non-Destructive Canvas Policy)**:
  - Invoked `RuntimeService::MemoryPressureAllWorkers()` + `GarbageCollectAllWorkers(true)` on L2.
  - Strictly preserved live WebGL contexts (`webgl.lose-context-on-memory-pressure = false`, `webgl.max-contexts = 64`, skipping WebGL in L3 `<canvas>` trim) so Maps/Three.js/Photopea/Figma never suffer black screens on wake.
- **Measured Impact**: `realworld_ultra_70_r1` dropped **`-2.05 GiB`** in a single round (`11.033 -> 8.983 GiB`, **-51.1% / -9.38 GiB vs Baseline**, `resident-unique` `7.53 -> 4.55 GiB`, 0 crashes); `ultra_110_v7` dropped `2.323 -> 2.100 GiB` (**-83.0% / -10.28 GiB vs Baseline**).

#### Wave I Round 2 (**Coded & Committed — Ready to Compile & Benchmark on Next Machine**)
Profiling `realworld_ultra_70_r1` exposed 5 additional non-destructive breakthroughs, all implemented in this commit (build was cleanly paused before completion per handoff request):
1. **Eliminate L3 Re-Pack Fault Storm (`3.14M -> ~0` faults) + `about:blank` Unblocking + Full `TaskController` Fault Safety**:
   - `ColdMemoryCompressor::CompressZoneChunks` and `BrowserChild::ApplyHibernationLevel(3/30)` immediately skip already-frozen zones (preventing `ArenaIter` / `ForEachColdArrayBuffer` from fault-decompressing and re-compressing frozen chunks).
   - `AllBrowserChildrenHibernatedAtLeast` ignores `about:` placeholder tabs (`RefPtr<Document>`), unblocking shared `web` processes held back by a blank anchor tab (~600–700 MiB).
   - Exported `JS::EnsureColdFaultHandlerOnHelperThread()` and called it in `xpcom/threads/TaskController.cpp` (`RunPoolThread`) so *every* pool thread on macOS has Mach exception parity with Linux/Windows.
2. **Hybrid LZ4 + Allocation-Free Raw-Deflate (`zlib`) Engine (`ColdMemoryCompressor.cpp`)**:
   - Keeps 4 GiB/s LZ4 for sparse blocks (`< 20%` ratio); automatically upgrades dense JS heap / bytecode blocks (`>= 20%`) to raw-deflate level 3 (`Codec::Zlib`) when `>= 15%` smaller; fault-decompresses with **zero heap allocations** via a 96 KiB static bump arena (`StaticInflateArena`) under `AutoColdSpinLock` (targets **-350 to -420 MiB** of the `897.9 MiB` compressed storage). Includes new GTest `UltraMemory.ColdMemoryCompressorHybridZlibAndPageFault`.
3. **Cold-Compress Read-Only JSRuntime Bytecode & Source (`735.3 + 186.2 = 921.5 MiB`)**:
   - Added `JS::ForEachColdRuntimeBuffers` (`GC.cpp`, `SharedStencil.h`, `SharedImmutableStringsCache.h`) & `ColdMemoryCompressor::CompressRuntimeBuffers` compressing `>= 32 KiB` immutable `SharedImmutableScriptData` and `SharedImmutableStringsCache` buffers with strong `RefPtr`/`SharedImmutableString` guards and `NotifyColdBufferReleased` destructor hooks.
4. **Idle Dedicated Web Workers Cold-Pack (`609.7 MiB`)**:
   - Added `RuntimeService::ColdPackAllWorkers()` -> `WorkerPrivate::ColdPackIdleWorkerInternal()` (`dom/workers/WorkerPrivate.{h,cpp}`) running shrinking GC + `DecommitUnusedArenas` + worker-thread `CompressRealmBuffers`/`CompressAllProcessZones` for 100%-L3 hidden processes (Google Maps `455 MiB`, TypeScript `67 MiB`, PDF.js `55 MiB`).
5. **Selective Subtree `PresShell::HibernateFrameTree()` with Iframes (`~350+ MiB` layout/Stylo) + `after_minimize` Re-Freeze**:
   - Upgraded `PresShell::HibernateFrameTree()` (`layout/base/PresShell.{h,cpp}`) to walk past iframe-ancestor chains and tear down frames + Servo `ElementData` on all pure-content sibling subtrees (storing `mHibernatedSubtreeRoots` for exact wake restoration) without disturbing live `<iframe>` frameloaders.
   - Added 1.2s deferred L3 re-pack after `memory-pressure` (`heap-minimize`) in `TabHibernationManager.sys.mjs` so `minimizeMemoryUsage` no longer inflates memory by thawing L3 zones.

---

## 4. Seamless Continuation Guide (Resume on Another Machine)

### 4.1 Clone & Worktree Setup
```bash
mkdir -p ~/develop/firefox && cd ~/develop/firefox
git clone --bare git@github.com:ZHDI-1/firefox.git .bare
echo "gitdir: ./.bare" > .git
git config remote.origin.fetch "+refs/heads/*:refs/remotes/origin/*"
git fetch origin --tags
git worktree add main main
git worktree add ultra firefox-ultra-memory

# Clone standalone test suite & mozconfigs:
git clone git@github.com:ZHDI-1/firefox-ultra-memory-bench.git bench
cp bench/mozconfigs/mozconfig.ultra ./mozconfig.ultra
# Edit MOZ_OBJDIR / sccache path in mozconfig.ultra to match your machine.
```

### 4.2 Exact Next Steps (In Priority Order)
1. **Verify Wave I Round 2 Build & Benchmarks**:
   - Build & run all 37 GTests (including `ColdMemoryCompressorHybridZlibAndPageFault`):
     ```bash
     cd ultra
     MOZCONFIG=$PWD/../mozconfig.ultra ./mach build
     MOZCONFIG=$PWD/../mozconfig.ultra ./mach gtest 'UltraMemory.*:Jemalloc*:PHC*'
     ```
   - Run 70-tab Real-World SPA benchmark (`realworld_ultra_70_r2`) & 110-tab Synthetic benchmark (`ultra_110_v8`) + `verify_l3_integrity.py` using `bench/` (see `bench/README.md`).
2. **Finish Wave I (Profiling, Iteration & Ablation)**:
   - Profile `realworld_ultra_70_r2` & `ultra_110_v8` `about:memory` reports and iterate until 2–3 consecutive rounds show no major breakthrough.
   - Run controlled `--setpref` ablation sweeps quantifying exact MiB contribution per ULTRA subsystem.
   - **Non-negotiable product guardrail**: Never introduce destructive foreground regressions (e.g., never force WebGL `LoseContext` that can black-screen pages lacking `webglcontextrestored`).
3. **Wave J — Independent White-Box Audit & Extreme Chaos Stress Testing (with Codex Astra 6.2 XHigh)**:
   - Run scoped white-box audits of `baseline-87cba2bc55..HEAD` using Codex (`gpt-6.2-astra`, `xhigh` reasoning) focusing on `ColdMemoryCompressor` concurrency/signal safety, `FrameArenaCage` / `CompactFramePtr32` lifetime, `BufferAllocator` compaction GC barriers, `PresShell` selective subtree hibernation, `UnifiedDOMHeap`, and `SharedROSnapshot`.
   - Fix all discovered bugs, add regression GTests, and build/run an extreme long-stability chaos stress test (`chaos_stress_test.py`: rapid tab churn, L0↔L3 flips, live mutations faulting `PROT_NONE` pages, `getComputedStyle`/`getBoundingClientRect` on hibernated tabs, BFCache multi-hop storms, GC+CC storms).
4. **Final Packaging & Delivery**:
   - Sync final `ULTRA_MEMORY_CHANGES.md` to `main` & `firefox-ultra-memory` and push both to `https://github.com/ZHDI-1/firefox`.
   - Stage standalone `ultra-app/Nightly.app`, verify integrity & chaos smoke tests after cleaning `obj-ultra`.
