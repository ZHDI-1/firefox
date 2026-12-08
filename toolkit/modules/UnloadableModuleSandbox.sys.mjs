/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/**
 * Firefox ULTRA Unloadable Transient .sys.mjs Realm Sandbox (Wave H, Point 10).
 *
 * Loads non-core on-demand chrome features (PDF tools, DevTools helpers,
 * Print Preview, Screenshots, Migration, AI/ML glue) into isolated per-feature
 * Cu.Sandbox Realms instead of pinning them permanently inside the immortal
 * Shared JSM Global. Unused realms are automatically nuked after 60s of idle
 * time (or immediately on ultra-parent-trim / memory-pressure) so their JS
 * zone, shapes, bytecode, and closures are completely reclaimed.
 */

const lazy = {};
ChromeUtils.defineESModuleGetters(lazy, {
  setTimeout: "resource://gre/modules/Timer.sys.mjs",
  clearTimeout: "resource://gre/modules/Timer.sys.mjs",
});

const DEFAULT_IDLE_UNLOAD_MS = 60000;

export const UnloadableModuleSandbox = {
  _realms: new Map(),
  _evictedCount: 0,

  /**
   * Load or retrieve an isolated, unloadable sandbox realm for `featureId`.
   * If `scriptURI` is provided, evaluates it inside the sandbox realm on first
   * load. Any access refreshes the 60s idle eviction timer.
   */
  acquire(featureId, scriptURI = null, idleMs = DEFAULT_IDLE_UNLOAD_MS) {
    let entry = this._realms.get(featureId);
    if (!entry) {
      const principal = Services.scriptSecurityManager.getSystemPrincipal();
      const sandbox = Cu.Sandbox(principal, {
        sandboxName: `ultra-unloadable:${featureId}`,
        wantGlobalProperties: ["fetch", "URL", "TextEncoder", "TextDecoder"],
        wantComponents: true,
        freshCompartment: true,
        freshZone: true,
      });
      if (scriptURI) {
        Services.scriptloader.loadSubScript(scriptURI, sandbox);
      }
      entry = {
        featureId,
        sandbox,
        lastAccess: ChromeUtils.now(),
        idleMs,
        timerId: null,
      };
      this._realms.set(featureId, entry);
    }
    entry.lastAccess = ChromeUtils.now();
    this._armTimer(entry);
    return entry.sandbox;
  },

  _armTimer(entry) {
    if (entry.timerId) {
      lazy.clearTimeout(entry.timerId);
    }
    entry.timerId = lazy.setTimeout(() => {
      entry.timerId = null;
      this.evict(entry.featureId);
    }, entry.idleMs);
  },

  /**
   * Immediately nuke a feature's isolated Realm so SpiderMonkey reclaims its
   * entire Zone, scripts, shapes, and heap objects on the next GC.
   */
  evict(featureId) {
    const entry = this._realms.get(featureId);
    if (!entry) {
      return false;
    }
    if (entry.timerId) {
      lazy.clearTimeout(entry.timerId);
      entry.timerId = null;
    }
    this._realms.delete(featureId);
    try {
      Cu.nukeSandbox(entry.sandbox);
      this._evictedCount++;
    } catch {
      // Ignore if already nuked during shutdown.
    }
    return true;
  },

  /**
   * Evict all sandboxes idle for at least `minIdleMs` (default 30s), called
   * during ultra-parent-trim and memory-pressure sweeps.
   */
  evictAllIdle(minIdleMs = 30000) {
    const now = ChromeUtils.now();
    let evicted = 0;
    for (const [id, entry] of Array.from(this._realms.entries())) {
      if (now - entry.lastAccess >= minIdleMs) {
        if (this.evict(id)) {
          evicted++;
        }
      }
    }
    if (evicted > 0) {
      try {
        Cu.forceGC();
      } catch {
        // Ignore.
      }
    }
    return evicted;
  },

  getStats() {
    return {
      activeRealms: this._realms.size,
      evictedTotal: this._evictedCount,
    };
  },
};
