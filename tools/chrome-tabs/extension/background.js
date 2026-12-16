// Background Service Worker for MyShell Browser Tab Sync
const NATIVE_HOST = "org.myshell.chrometabs";
let port = null;

function connectHost() {
  try {
    port = chrome.runtime.connectNative(NATIVE_HOST);

    port.onMessage.addListener((msg) => {
      if (!msg || !msg.action) return;
      if (msg.action === "activateTab" && msg.tabId) {
        chrome.tabs.update(msg.tabId, { active: true }, (tab) => {
          if (tab && tab.windowId) {
            chrome.windows.update(tab.windowId, { focused: true });
          }
        });
      } else if (msg.action === "newTab") {
        const open = (windowId) => chrome.tabs.create(
          Object.assign({ active: true }, windowId ? { windowId } : {}, msg.url ? { url: msg.url } : {}),
          (tab) => {
            if (tab && tab.windowId) chrome.windows.update(tab.windowId, { focused: true });
          });
        if (msg.windowId) {
          chrome.windows.get(msg.windowId, (w) => open(chrome.runtime.lastError || !w ? 0 : w.id));
        } else {
          open(0);
        }
      } else if (msg.action === "requestTabs") {
        broadcastWindows();
      }
    });

    port.onDisconnect.addListener(() => {
      console.warn("Disconnected from native host:", chrome.runtime.lastError?.message);
      port = null;
      // Reconnect after delay
      setTimeout(connectHost, 3000);
    });

    // Send initial windows and tabs
    broadcastWindows();
  } catch (err) {
    console.error("Failed to connect to native host:", err);
  }
}

function broadcastWindows() {
  if (!port) return;
  chrome.windows.getAll({ populate: true }, (windows) => {
    if (chrome.runtime.lastError || !windows || windows.length === 0) {
      // Fallback query if getAll is empty
      chrome.tabs.query({}, (tabs) => {
        if (!tabs) return;
        try {
          port.postMessage({
            type: "tabsUpdate",
            tabs: tabs.map(t => ({
              id: t.id,
              windowId: t.windowId,
              title: t.title || "Untitled Tab",
              url: t.url || "",
              favIconUrl: t.favIconUrl || "",
              active: !!t.active
            }))
          });
        } catch (e) {
          console.warn("Failed fallback post:", e);
        }
      });
      return;
    }

    const windowList = windows.map(w => {
      const activeTab = (w.tabs || []).find(t => t.active);
      return {
        windowId: w.id,
        focused: !!w.focused,
        activeTabTitle: activeTab ? (activeTab.title || "") : "",
        tabs: (w.tabs || []).map(t => ({
          id: t.id,
          windowId: t.windowId,
          title: t.title || "Untitled Tab",
          url: t.url || "",
          favIconUrl: t.favIconUrl || "",
          active: !!t.active
        }))
      };
    });

    try {
      port.postMessage({ type: "windowsUpdate", windows: windowList });
    } catch (e) {
      console.warn("Failed to post windows to native host:", e);
    }
  });
}

// Track tab lifecycle events
chrome.tabs.onCreated.addListener(() => broadcastWindows());
chrome.tabs.onRemoved.addListener(() => broadcastWindows());
chrome.tabs.onUpdated.addListener((tabId, changeInfo) => {
  if (changeInfo.title || changeInfo.url || changeInfo.favIconUrl || changeInfo.status === "complete") {
    broadcastWindows();
  }
});
chrome.tabs.onActivated.addListener(() => broadcastWindows());
chrome.tabs.onMoved.addListener(() => broadcastWindows());
chrome.tabs.onAttached.addListener(() => broadcastWindows());
chrome.tabs.onDetached.addListener(() => broadcastWindows());

// Track window lifecycle events
chrome.windows.onCreated.addListener(() => broadcastWindows());
chrome.windows.onRemoved.addListener(() => broadcastWindows());
chrome.windows.onFocusChanged.addListener(() => broadcastWindows());

// Connect immediately on load
connectHost();
