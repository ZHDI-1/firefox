/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/**
 * Firefox ULTRA Five-Tier Background Tab Hibernation State Machine
 * (L0 Active -> L1 Shed-Transient -> L2 Compact&Freeze -> L3 Cold-Pack -> L4 Full-Discard)
 * plus Parent Process Idle Memory Trimmer.
 */

import { XPCOMUtils } from "resource://gre/modules/XPCOMUtils.sys.mjs";

const lazy = {};
ChromeUtils.defineESModuleGetters(lazy, {
  setInterval: "resource://gre/modules/Timer.sys.mjs",
  clearInterval: "resource://gre/modules/Timer.sys.mjs",
  setTimeout: "resource://gre/modules/Timer.sys.mjs",
  TabUnloader: "moz-src:///browser/components/tabbrowser/TabUnloader.sys.mjs",
  UnloadableModuleSandbox: "resource://gre/modules/UnloadableModuleSandbox.sys.mjs",
});

const PREF_ENABLED = "browser.tabs.hibernation.enabled";
const PREF_L1_MS = "browser.tabs.hibernation.l1DelayMs";
const PREF_L2_MS = "browser.tabs.hibernation.l2DelayMs";
const PREF_L3_MS = "browser.tabs.hibernation.l3DelayMs";
const PREF_TICK_MS = "browser.tabs.hibernation.tickMs";

export var TabHibernationManager = {
  _initialized: false,
  _timerId: null,
  _tabTiers: new WeakMap(),
  _lastActiveTime: new WeakMap(),
  _lastRepackTime: new WeakMap(),
  _lastParentTrimAt: 0,
  _lastTabCountSeen: 0,

  init() {
    if (this._initialized) {
      return;
    }
    this._initialized = true;

    XPCOMUtils.defineLazyPreferenceGetter(this, "enabled", PREF_ENABLED, true);
    XPCOMUtils.defineLazyPreferenceGetter(this, "l1DelayMs", PREF_L1_MS, 12000);
    XPCOMUtils.defineLazyPreferenceGetter(this, "l2DelayMs", PREF_L2_MS, 35000);
    XPCOMUtils.defineLazyPreferenceGetter(this, "l3DelayMs", PREF_L3_MS, 60000);
    XPCOMUtils.defineLazyPreferenceGetter(this, "tickMs", PREF_TICK_MS, 5000);

    Services.obs.addObserver(this, "browser-delayed-startup-finished");
    Services.obs.addObserver(this, "memory-pressure");
    Services.obs.addObserver(this, "quit-application");

    // Attach to any already-open browser windows.
    for (let win of Services.wm.getEnumerator("navigator:browser")) {
      this._attachWindow(win);
    }

    this._timerId = lazy.setInterval(() => this._tick(), this.tickMs);
  },

  _attachWindow(win) {
    if (!win || win.closed || !win.gBrowser || win.__ultraHibernationAttached) {
      return;
    }
    win.__ultraHibernationAttached = true;
    const now = ChromeUtils.now();
    for (const tab of win.gBrowser.tabs) {
      if (!this._lastActiveTime.has(tab)) {
        this._lastActiveTime.set(tab, now);
      }
      this._tabTiers.set(tab, 0);
    }

    const onTabSelect = event => {
      const selected = event.target;
      const prev = event.detail?.previousTab;
      const t = ChromeUtils.now();
      if (prev) {
        this._lastActiveTime.set(prev, t);
      }
      if (selected) {
        this._lastActiveTime.set(selected, t);
        this._setTabTier(selected, 0);
      }
    };

    const onTabOpen = event => {
      const tab = event.target;
      if (tab) {
        this._lastActiveTime.set(tab, ChromeUtils.now());
        this._tabTiers.set(tab, 0);
      }
    };

    win.gBrowser.tabContainer.addEventListener("TabSelect", onTabSelect);
    win.gBrowser.tabContainer.addEventListener("TabOpen", onTabOpen);
  },

  _isProtectedTab(tab) {
    if (!tab || tab.selected || tab.closing || !tab.linkedBrowser) {
      return true;
    }
    if (tab.hasAttribute("pending") || tab.hasAttribute("crashed")) {
      return true;
    }
    // Never freeze/hibernate tabs actively playing audio or capturing media.
    if (tab.soundPlaying || tab.hasAttribute("sharing")) {
      return true;
    }
    const uri = tab.linkedBrowser.currentURI;
    if (!uri) {
      return true;
    }
    if (
      uri.schemeIs("about") ||
      uri.schemeIs("chrome") ||
      uri.schemeIs("resource")
    ) {
      return true;
    }
    return false;
  },

  _setTabTier(tab, level) {
    const prev = this._tabTiers.get(tab) || 0;
    if (prev === level && level !== 0) {
      return;
    }
    const browser = tab.linkedBrowser;
    const fl = browser?.frameLoader;
    if (!fl || !fl.isRemoteFrame) {
      this._tabTiers.set(tab, 0);
      return;
    }
    try {
      fl.setHibernationLevel(level);
      this._tabTiers.set(tab, level);
      if (level > 0) {
        tab.setAttribute("ultra-hibernation-tier", String(level));
      } else {
        tab.removeAttribute("ultra-hibernation-tier");
      }
    } catch {
      // FrameLoader may be tearing down.
    }
  },

  _tick() {
    if (!this.enabled) {
      return;
    }

    const now = ChromeUtils.now();
    const l1 = this.l1DelayMs;
    const l2 = this.l2DelayMs;
    const l3 = this.l3DelayMs;

    let totalTabs = 0;
    let promotedThisTick = 0;
    // Cap per-tick heavy L2/L3 promotions to keep parent UI smooth while
    // still advancing 100+ background tabs promptly.
    const maxHeavyPerTick = 48;

    for (let win of Services.wm.getEnumerator("navigator:browser")) {
      if (!win || win.closed || !win.gBrowser) {
        continue;
      }
      this._attachWindow(win);
      const tabs = win.gBrowser.tabs;
      totalTabs += tabs.length;

      // Firefox ULTRA (Wave H, Point 10): Enable Parent Tab Bar CSS DOM
      // virtualization once a window has >= 24 tabs so off-screen tab nodes
      // skip layout/paint work in the Parent process.
      const tabContainer = win.gBrowser.tabContainer;
      if (tabContainer) {
        if (tabs.length >= 24) {
          if (!tabContainer.hasAttribute("ultra-virtualized")) {
            tabContainer.setAttribute("ultra-virtualized", "true");
          }
        } else if (tabs.length < 20 && tabContainer.hasAttribute("ultra-virtualized")) {
          tabContainer.removeAttribute("ultra-virtualized");
        }
      }

      for (const tab of tabs) {
        if (tab.selected) {
          this._lastActiveTime.set(tab, now);
          if ((this._tabTiers.get(tab) || 0) !== 0) {
            this._setTabTier(tab, 0);
          }
          continue;
        }
        if (this._isProtectedTab(tab)) {
          continue;
        }

        let lastActive = this._lastActiveTime.get(tab);
        if (lastActive === undefined) {
          lastActive = now;
          this._lastActiveTime.set(tab, now);
        }

        const idleMs = now - lastActive;
        const curTier = this._tabTiers.get(tab) || 0;
        let targetTier = 0;
        if (idleMs >= l3) {
          targetTier = 3;
        } else if (idleMs >= l2) {
          targetTier = 2;
        } else if (idleMs >= l1) {
          targetTier = 1;
        }

        if (targetTier > curTier) {
          if (targetTier >= 2) {
            if (promotedThisTick >= maxHeavyPerTick) {
              continue;
            }
            promotedThisTick++;
          }
          this._setTabTier(tab, targetTier);
          if (targetTier >= 3) {
            this._lastRepackTime.set(tab, now);
          }
        } else if (curTier >= 3) {
          // Periodic L3 re-pack pass (every 45s) — zero-cost for already-frozen
          // zones, re-freezes any zones thawed by CC or minimizeMemoryUsage.
          const lastRepack = this._lastRepackTime.get(tab) || lastActive;
          if (now - lastRepack >= 45000 && promotedThisTick < maxHeavyPerTick) {
            promotedThisTick++;
            this._lastRepackTime.set(tab, now);
            try {
              const fl = tab.linkedBrowser?.frameLoader;
              if (fl && fl.isRemoteFrame) {
                fl.setHibernationLevel(30);
              }
            } catch {
              // Ignore teardown.
            }
          }
        }
      }
    }

    // Parent Process Chrome UI Idle Slimmer (Idea 10):
    // When many tabs have been opened and parent memory builds up, periodically
    // trigger a gentle parent-process GC/CC + SurfaceCache/allocator trim.
    if (
      totalTabs >= 15 &&
      (totalTabs !== this._lastTabCountSeen || now - this._lastParentTrimAt > 30000) &&
      now - this._lastParentTrimAt > 18000
    ) {
      this._lastTabCountSeen = totalTabs;
      this._lastParentTrimAt = now;
      this._trimParentProcess();
    }
  },

  _trimParentProcess() {
    try {
      // Evict idle transient chrome feature sandbox realms before parent trim.
      lazy.UnloadableModuleSandbox.evictAllIdle(30000);
      // Gently trim Parent process WebRender caches, SurfaceCache, font caches,
      // JS/CC heaps, and jemalloc dirty/freed pages without broadcasting
      // memory-pressure to content tabs.
      Services.obs.notifyObservers(null, "ultra-parent-trim");
    } catch {
      // Ignore during shutdown.
    }
  },

  observe(subject, topic, data) {
    if (topic === "browser-delayed-startup-finished") {
      this._attachWindow(subject);
    } else if (topic === "memory-pressure") {
      // Immediately push all unprotected background tabs at least to L2/L3,
      // and trim the parent process.
      for (let win of Services.wm.getEnumerator("navigator:browser")) {
        if (!win || win.closed || !win.gBrowser) {
          continue;
        }
        for (const tab of win.gBrowser.tabs) {
          if (!this._isProtectedTab(tab)) {
            this._setTabTier(tab, 3);
          }
        }
      }
      this._trimParentProcess();
      // After heap-minimize / memory-pressure finishes its synchronous full GC
      // (which thaws L3-frozen zones for collection), re-pack all quiet L3 tabs
      // so frozen memory stays compressed instead of inflating after minimize!
      if (data === "heap-minimize" || data === "low-memory") {
        lazy.setTimeout(() => {
          for (let win of Services.wm.getEnumerator("navigator:browser")) {
            if (!win || win.closed || !win.gBrowser) {
              continue;
            }
            for (const tab of win.gBrowser.tabs) {
              if (!this._isProtectedTab(tab) && (this._tabTiers.get(tab) || 0) >= 3) {
                try {
                  const fl = tab.linkedBrowser?.frameLoader;
                  if (fl && fl.isRemoteFrame) {
                    fl.setHibernationLevel(30);
                  }
                } catch {
                  // Ignore teardown.
                }
              }
            }
          }
        }, 1200);
      }
      // If ongoing critical pressure, let TabUnloader handle L4 discard.
      if (data === "heap-minimize") {
        try {
          lazy.TabUnloader.unloadTabAsync?.(null);
        } catch {
          // Non-fatal.
        }
      }
    } else if (topic === "quit-application") {
      if (this._timerId) {
        lazy.clearInterval(this._timerId);
        this._timerId = null;
      }
      Services.obs.removeObserver(this, "browser-delayed-startup-finished");
      Services.obs.removeObserver(this, "memory-pressure");
      Services.obs.removeObserver(this, "quit-application");
    }
  },
};
