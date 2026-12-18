import { Tileset3D, GeoJsonDataSource, Cartesian3 } from "/web/dist/geocloud.bundle.js?v=pixels";
import { mountVectorCatalog } from "./vector-catalog.js";

const TILESET_ERROR_TEXT = {
  "tileset-load-failed": "无法读取 3D Tiles 数据源",
  "tileset-load-timeout": "3D Tiles 数据源请求超时",
  "tileset-config-invalid": "3D Tiles 数据源配置无效",
};

function createButton(label, { id, disabled = false } = {}) {
  const button = document.createElement("button");
  button.type = "button";
  button.textContent = label;
  if (id) button.id = id;
  button.disabled = disabled;
  return button;
}

function createLabeledControl(labelText, control) {
  const label = document.createElement("label");
  label.className = "overlay-field";
  const caption = document.createElement("span");
  caption.textContent = labelText;
  label.append(caption, control);
  return label;
}

export function hasExampleOverlay(example) {
  if (example?.id === "geojson" || example?.id === "vector-import") return true;
  if (!example?.layers) return false;
  return example.layers.some(
    (layer) => (layer.kind === "tileset" && layer.runtime) || layer.kind === "vector",
  );
}

function mountVectorExample(_container, viewer) {
  const catalog = mountVectorCatalog(viewer);
  return {
    getActiveTileset: () => null,
    destroy() {
      catalog.destroy();
    },
  };
}

function mountTilesetOverlay(container, layer, viewer, onError) {
  container.replaceChildren();

  let tileset = null;
  let operation = 0;
  let disposed = false;

  const formatError = (error) => TILESET_ERROR_TEXT[error?.message] ?? error?.message ?? String(error);

  async function load() {
    const current = ++operation;
    try {
      const next = await Tileset3D.fromLayerId(layer.id);
      if (disposed || current !== operation) return;
      await viewer.scene.primitives.add(next);
      if (disposed || current !== operation) {
        if (!next.isDestroyed()) await viewer.scene.primitives.remove(next).catch(() => {});
        return;
      }
      tileset = next;
    } catch (error) {
      if (!disposed && current === operation) onError?.(formatError(error));
    }
  }

  void load();

  return {
    getActiveTileset: () => tileset,
    destroy() {
      disposed = true;
      operation++;
      container.replaceChildren();
    },
  };
}

function mountVectorOverlay(container, layer, viewer, onError) {
  const panel = document.createElement("div");
  panel.className = "overlay-panel";

  const row = document.createElement("div");
  row.className = "overlay-controls";
  row.setAttribute("role", "group");
  row.setAttribute("aria-label", "矢量图层");

  const addButton = createButton("添加图层");
  const removeButton = createButton("移除图层");
  const showButton = createButton("显示图层");
  const hideButton = createButton("隐藏图层");
  const message = document.createElement("div");
  message.className = "overlay-message";
  message.setAttribute("role", "status");

  row.append(addButton, removeButton, showButton, hideButton);
  panel.append(row, message);
  container.replaceChildren(panel);

  let dataSource = null;
  let disposed = false;

  async function ensureHandle() {
    if (!dataSource || dataSource.isDestroyed()) {
      dataSource = await GeoJsonDataSource.fromLayerId(layer.id);
    }
    return dataSource;
  }

  async function runAction(action) {
    message.textContent = "";
    try {
      await action();
    } catch (error) {
      if (disposed) return;
      const text = error?.code === "layer-removed" || error?.message === "layer-removed"
        ? "请先添加图层"
        : (error?.message ?? String(error));
      message.textContent = text;
      onError?.(text);
    }
  }

  addButton.addEventListener("click", () => {
    void runAction(async () => {
      const handle = await ensureHandle();
      await viewer.dataSources.add(handle);
    });
  });
  removeButton.addEventListener("click", () => {
    void runAction(async () => {
      if (!dataSource || dataSource.isDestroyed()) throw new Error("layer-removed");
      const target = dataSource;
      dataSource = null;
      await viewer.dataSources.remove(target);
    });
  });
  showButton.addEventListener("click", () => {
    void runAction(async () => {
      if (!dataSource || dataSource.isDestroyed()) throw new Error("layer-removed");
      await dataSource.setShow(true);
    });
  });
  hideButton.addEventListener("click", () => {
    void runAction(async () => {
      if (!dataSource || dataSource.isDestroyed()) throw new Error("layer-removed");
      await dataSource.setShow(false);
    });
  });

  void runAction(async () => {
    const handle = await ensureHandle();
    if (!disposed) await viewer.dataSources.add(handle);
  });

  return {
    getActiveTileset: () => null,
    destroy() {
      disposed = true;
      container.replaceChildren();
    },
  };
}

function mountMapGisConvertOverlay(container, viewer, onError) {
  const panel = document.createElement("div");
  panel.className = "overlay-panel";

  const row = document.createElement("div");
  row.className = "overlay-controls";
  row.setAttribute("role", "group");
  row.setAttribute("aria-label", "MapGIS 数据转换");

  const dataInput = document.createElement("input");
  dataInput.type = "file";
  dataInput.multiple = true;
  dataInput.accept = ".wp,.wl,.wt,.zip,.shp,.shx,.dbf,.prj,.geojson,.json,.gpkg,.kml,.gpx,.csv,.tab,.mif,.dxf,.sqlite";

  const crsSelect = document.createElement("select");
  crsSelect.innerHTML = `<option value="">自动 / 未指定</option>`;

  const prjInput = document.createElement("input");
  prjInput.type = "file";
  prjInput.accept = ".prj,.PRJ";

  const exportSelect = document.createElement("select");
  exportSelect.innerHTML = `<option value="ESRI Shapefile|.shp">ESRI Shapefile</option>`;

  const loadButton = createButton("加载到地球");
  const exportButton = createButton("导出", { disabled: true });
  const clearButton = createButton("清空", { disabled: true });
  const message = document.createElement("div");
  message.className = "overlay-message";
  message.setAttribute("role", "status");

  row.append(
    createLabeledControl("数据", dataInput),
    createLabeledControl("坐标系", crsSelect),
    createLabeledControl("或 PRJ", prjInput),
    loadButton,
    createLabeledControl("导出", exportSelect),
    exportButton,
    clearButton,
  );
  panel.append(row, message);
  container.replaceChildren(panel);

  let importId = null;
  let disposed = false;

  function setMessage(text, isError = false) {
    message.textContent = text || "";
    message.dataset.error = String(!!isError);
    if (isError && text) onError?.(text);
  }

  async function readError(response) {
    try {
      const payload = await response.json();
      return payload.error || payload.message || response.statusText;
    } catch {
      return response.statusText || "请求失败";
    }
  }

  function credentials() {
    const session = viewer?.session;
    if (!session?.sessionId || !session?.token) throw new Error("需要已连接的 GeoCloud 会话");
    return session;
  }

  async function initMeta() {
    try {
      const response = await fetch("/api/vector-import/crs/presets");
      if (!response.ok) throw new Error(await readError(response));
      const { presets } = await response.json();
      for (const preset of presets || []) {
        const option = document.createElement("option");
        option.value = preset.id;
        option.textContent = preset.name;
        crsSelect.append(option);
      }
    } catch (error) {
      setMessage("坐标系预设不可用：" + error.message + "（请确认 mapgis-sidecar 已启动）", true);
    }

    try {
      const response = await fetch("/api/vector-import/formats");
      if (!response.ok) return;
      const { formats } = await response.json();
      for (const format of formats || []) {
        if (format.driver === "ESRI Shapefile") continue;
        const option = document.createElement("option");
        const ext = format.extensions?.[0] || "";
        option.value = `${format.driver}|${ext}`;
        option.textContent = format.name;
        exportSelect.append(option);
      }
    } catch {
      // Keep the default Shapefile option.
    }
  }

  loadButton.addEventListener("click", () => {
    void (async () => {
      setMessage("正在转换并加载…");
      loadButton.disabled = true;
      try {
        if (!dataInput.files?.length) throw new Error("请选择数据文件");
        const session = credentials();
        const form = new FormData();
        for (const file of dataInput.files) form.append("file", file, file.name);
        if (prjInput.files?.[0]) form.append("prj", prjInput.files[0], prjInput.files[0].name);
        if (crsSelect.value) form.append("crsPresetId", crsSelect.value);
        const response = await fetch(
          `/api/vector-import?sessionId=${encodeURIComponent(session.sessionId)}&token=${encodeURIComponent(session.token)}`,
          { method: "POST", body: form },
        );
        if (!response.ok) throw new Error(await readError(response));
        const result = await response.json();
        if (disposed) return;
        importId = result.importId;
        await viewer.scene.select(result.sceneId);
        if (result.camera) {
          await viewer.camera.flyTo({
            destination: Cartesian3.fromDegrees(result.camera.lon, result.camera.lat, result.camera.rangeM),
          });
        }
        exportButton.disabled = false;
        clearButton.disabled = false;
        setMessage(`已加载 ${result.fileName || ""} · ${result.featureCount} 要素 · ${result.crs || "未知坐标系"}`);
      } catch (error) {
        if (!disposed) setMessage(error.message, true);
      } finally {
        if (!disposed) loadButton.disabled = false;
      }
    })();
  });

  exportButton.addEventListener("click", () => {
    void (async () => {
      if (!importId) return;
      try {
        const session = credentials();
        const [driver, ext] = (exportSelect.value || "ESRI Shapefile|.shp").split("|");
        const params = new URLSearchParams({
          sessionId: session.sessionId,
          token: session.token,
          driver,
        });
        if (ext) params.set("ext", ext);
        const response = await fetch(`/api/vector-import/${encodeURIComponent(importId)}/export?${params}`);
        if (!response.ok) throw new Error(await readError(response));
        const blob = await response.blob();
        const url = URL.createObjectURL(blob);
        const anchor = document.createElement("a");
        anchor.href = url;
        const base = dataInput.files?.[0]?.name?.replace(/\.[^.]+$/, "") || "export";
        anchor.download = `${base}.zip`;
        anchor.click();
        URL.revokeObjectURL(url);
        setMessage("导出完成");
      } catch (error) {
        if (!disposed) setMessage(error.message, true);
      }
    })();
  });

  clearButton.addEventListener("click", () => {
    void (async () => {
      if (!importId) return;
      try {
        const session = credentials();
        const response = await fetch(`/api/vector-import/${encodeURIComponent(importId)}`, {
          method: "DELETE",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ sessionId: session.sessionId, token: session.token }),
        });
        if (!response.ok) throw new Error(await readError(response));
        importId = null;
        exportButton.disabled = true;
        clearButton.disabled = true;
        await viewer.scene.select("vector-import");
        setMessage("已清空导入");
      } catch (error) {
        if (!disposed) setMessage(error.message, true);
      }
    })();
  });

  void initMeta();

  return {
    getActiveTileset: () => null,
    destroy() {
      disposed = true;
      container.replaceChildren();
    },
  };
}

export function mountExampleOverlay(container, example, viewer, { onError } = {}) {
  container.replaceChildren();
  if (example?.id === "geojson") return viewer ? mountVectorExample(container, viewer) : null;
  if (example?.id === "vector-import") return viewer ? mountMapGisConvertOverlay(container, viewer, onError) : null;
  if (!example?.layers || !viewer) return null;

  const tilesetLayer = example.layers.find((layer) => layer.kind === "tileset" && layer.runtime);
  if (tilesetLayer) {
    return mountTilesetOverlay(container, tilesetLayer, viewer, onError);
  }

  const vectorLayer = example.layers.find((layer) => layer.kind === "vector");
  if (vectorLayer) {
    return mountVectorOverlay(container, vectorLayer, viewer, onError);
  }

  return null;
}
