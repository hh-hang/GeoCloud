import { hasExampleOverlay, mountExampleOverlay } from "./overlays.js";

export function mountWorkbench(initialExamples, { runExample, getViewer, onConnected }) {
  const byId = (id) => document.getElementById(id);
  const workbench = byId("workbench");
  const menuToggle = byId("menu-toggle");
  const mobileActiveTitle = byId("mobile-active-title");
  const list = byId("example-list");
  const emptyHint = byId("example-empty");
  const filterInput = byId("example-filter");
  const filterClear = byId("example-filter-clear");
  const status = byId("example-status");
  const overlayHost = byId("example-overlay");

  const mobileQuery = window.matchMedia("(max-width: 768px)");
  const rows = new Map();
  let catalogEntries = [];
  let selected = null;
  let activeId = null;
  let pending = null;
  let busy = false;
  let activeOverlay = null;

  function setDrawerOpen(open) {
    if (!workbench || !menuToggle) return;
    const active = Boolean(open) && mobileQuery.matches;
    workbench.classList.toggle("open", active);
    document.body.classList.toggle("drawer-open", active);
    menuToggle.setAttribute("aria-expanded", String(active));
    menuToggle.setAttribute("aria-label", active ? "收起示例列表" : "展开示例列表");
  }

  function showMessage(message, error = false) {
    status.textContent = message;
    status.dataset.error = String(error);
  }

  function clearOverlay() {
    activeOverlay?.destroy();
    activeOverlay = null;
  }

  function renderSelection() {
    for (const [id, row] of rows) {
      row.setAttribute("aria-current", String(id === selected?.id));
      row.dataset.live = String(id === activeId);
      row.title = id === activeId ? "当前场景" : "";
    }
    if (mobileActiveTitle) {
      mobileActiveTitle.textContent = selected?.title ?? "";
    }
  }

  function applyFilter() {
    const query = filterInput.value.trim().toLowerCase();
    filterClear.hidden = !query;
    let visibleCount = 0;
    for (const example of catalogEntries) {
      const row = rows.get(example.id);
      if (!row) continue;
      const haystack = `${example.title ?? ""} ${example.id ?? ""} ${example.format ?? ""}`.toLowerCase();
      const matched = !query || haystack.includes(query);
      row.hidden = !matched;
      if (matched) visibleCount++;
    }
    emptyHint.hidden = visibleCount > 0 || catalogEntries.length === 0;
  }

  // Keep scene changes in order. A newer click replaces a still-queued selection.
  async function requestExample(example) {
    if (!example) return;
    pending = example;
    const previousTileset = activeOverlay?.getActiveTileset?.() ?? null;
    clearOverlay();
    showMessage("正在加载 " + example.title);
    if (busy) return;
    busy = true;
    try {
      while (pending) {
        const target = pending;
        pending = null;
        try {
          const result = await runExample(target, { previousTileset });
          activeId = result.activeId;
          if (pending) continue;
          renderSelection();
          activeOverlay = mountExampleOverlay(overlayHost, target, getViewer(), {
            onError: (msg) => showMessage(msg, true),
          });
          if (!pending) showMessage("");
        } catch (error) {
          if (!pending) showMessage(error.message, true);
        }
      }
    } finally {
      busy = false;
      renderSelection();
    }
  }

  function applyCatalog({ examples, activeId: liveId }) {
    catalogEntries = examples;
    activeId = liveId;
    list.replaceChildren();
    rows.clear();

    for (const example of examples) {
      const button = document.createElement("button");
      button.type = "button";
      button.className = "example-item";

      const thumbnail = document.createElement("img");
      thumbnail.className = "example-thumbnail";
      thumbnail.alt = "";
      thumbnail.width = 240;
      thumbnail.height = 150;
      const placeholder = "./images/placeholder.png";
      const screenshot = example.thumbnail || `./screenshots/${encodeURIComponent(example.id)}.jpg`;
      thumbnail.addEventListener("error", () => {
        if (!thumbnail.src.endsWith("/images/placeholder.png")) thumbnail.src = placeholder;
      });
      thumbnail.src = screenshot;

      const caption = document.createElement("span");
      caption.className = "example-caption";
      const title = document.createElement("span");
      title.className = "example-name";
      title.textContent = example.title;
      caption.append(title);

      button.append(thumbnail, caption);
      button.addEventListener("click", () => {
        selected = example;
        renderSelection();
        setDrawerOpen(false);
        void requestExample(example);
      });

      rows.set(example.id, button);
      list.append(button);
    }

    selected = examples.find((entry) => entry.id === activeId) || examples[0] || null;
    renderSelection();
    applyFilter();

    if (selected && selected.id === activeId && hasExampleOverlay(selected)) {
      const initialTarget = selected;
      onConnected(() => {
        if (selected?.id === initialTarget.id && !busy && !activeOverlay) {
          activeOverlay = mountExampleOverlay(overlayHost, initialTarget, getViewer(), {
            onError: (msg) => showMessage(msg, true),
          });
        }
      });
    }
  }

  menuToggle?.addEventListener("click", () => {
    setDrawerOpen(!workbench?.classList.contains("open"));
  });
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && workbench?.classList.contains("open")) {
      setDrawerOpen(false);
    }
  });
  mobileQuery.addEventListener("change", (event) => {
    if (!event.matches) setDrawerOpen(false);
  });

  filterInput.addEventListener("input", applyFilter);
  filterClear.addEventListener("click", () => {
    filterInput.value = "";
    applyFilter();
    filterInput.focus();
  });

  initialExamples.then((catalog) => {
    if (!catalog) throw new Error("无法加载示例，请确认服务已更新并启动");
    applyCatalog(catalog);
  }).catch((error) => showMessage(error.message, true));

  return { clearOverlay, closeDrawer: () => setDrawerOpen(false) };
}
