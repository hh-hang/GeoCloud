import {
  Cartesian3,
  Color,
  GeoJsonDataSource,
  Rectangle,
  ScreenSpaceEventHandler,
  ScreenSpaceEventType,
} from "/web/dist/geocloud.bundle.js?v=pixels";

const lon0 = 112.9272;
const lat0 = 28.2254;
const dLon = 0.00105;
const dLat = 0.00096;
const view = { lon: 112.9304, lat: 28.2268, rangeM: 1500 };

function at(col, row, height = 34) {
  return Cartesian3.fromDegrees(lon0 + col * dLon, lat0 + row * dLat, height);
}

function cell(col, row) {
  return [lon0 + col * dLon, lat0 + row * dLat];
}

function paint(hex) {
  return Color.fromCssColorString(hex);
}

function tag(text) {
  return { text, fillColor: Color.WHITE, outlineColor: Color.BLACK };
}

function square(lon, lat, height, dx, dy) {
  return [
    Cartesian3.fromDegrees(lon - dx, lat - dy, height),
    Cartesian3.fromDegrees(lon + dx, lat - dy, height),
    Cartesian3.fromDegrees(lon + dx, lat + dy, height),
    Cartesian3.fromDegrees(lon - dx, lat + dy, height),
  ];
}

function ring(lon, lat, dx, dy) {
  return [
    [lon - dx, lat - dy],
    [lon + dx, lat - dy],
    [lon + dx, lat + dy],
    [lon - dx, lat + dy],
    [lon - dx, lat - dy],
  ];
}

function feature(id, name, geometry) {
  return { type: "Feature", id, properties: { name, kind: id }, geometry };
}

function catalogGeoJson() {
  const point = cell(5, 3);
  const multiPoint = cell(6, 3);
  const line = cell(5, 2);
  const multiLine = cell(6, 2);
  const polygon = cell(5, 1);
  const multiPolygon = cell(6, 1);
  const mixed = cell(5, 0);
  return {
    type: "FeatureCollection",
    features: [
      feature("geo-point", "矢量·点", { type: "Point", coordinates: point }),
      feature("geo-multi-point", "矢量·多点", {
        type: "MultiPoint",
        coordinates: [
          [multiPoint[0] - 0.00022, multiPoint[1] - 0.00016],
          [multiPoint[0] + 0.00022, multiPoint[1] + 0.00016],
        ],
      }),
      feature("geo-line", "矢量·线", {
        type: "LineString",
        coordinates: [
          [line[0] - 0.00034, line[1] - 0.0002],
          [line[0], line[1] + 0.00018],
          [line[0] + 0.00034, line[1] - 0.00012],
        ],
      }),
      feature("geo-multi-line", "矢量·多线", {
        type: "MultiLineString",
        coordinates: [
          [[multiLine[0] - 0.0003, multiLine[1] - 0.00018], [multiLine[0] + 0.0001, multiLine[1] + 0.00016]],
          [[multiLine[0] - 0.0001, multiLine[1] - 0.0002], [multiLine[0] + 0.00032, multiLine[1] + 0.00008]],
        ],
      }),
      feature("geo-polygon", "矢量·面", {
        type: "Polygon",
        coordinates: [ring(polygon[0], polygon[1], 0.00034, 0.00026), ring(polygon[0], polygon[1], 0.00014, 0.0001)],
      }),
      feature("geo-multi-polygon", "矢量·多面", {
        type: "MultiPolygon",
        coordinates: [
          [ring(multiPolygon[0] - 0.0002, multiPolygon[1], 0.00014, 0.00016)],
          [ring(multiPolygon[0] + 0.00022, multiPolygon[1], 0.00014, 0.00016)],
        ],
      }),
      feature("geo-collection", "矢量·组合", {
        type: "GeometryCollection",
        geometries: [
          { type: "Point", coordinates: [mixed[0] - 0.00016, mixed[1]] },
          { type: "LineString", coordinates: [[mixed[0] - 0.00005, mixed[1] - 0.00018], [mixed[0] + 0.00032, mixed[1] + 0.00018]] },
        ],
      }),
    ],
  };
}

function markCatalog() {
  const surface = (hex) => ({ material: paint(hex), outline: true, outlineColor: Color.WHITE });
  const [polyLon, polyLat] = cell(0, 2);
  const [holeLon, holeLat] = cell(1, 2);
  const [extrudeLon, extrudeLat] = cell(2, 2);
  const [rectLon, rectLat] = cell(3, 2);
  const [rect2Lon, rect2Lat] = cell(0, 1);
  const [lineLon, lineLat] = cell(3, 3);
  return [
    { id: "mark-point", name: "点", position: at(0, 3, 40), point: { pixelSize: 14, color: Color.YELLOW }, label: tag("点"), properties: { kind: "point" } },
    { id: "mark-billboard", name: "图标", position: at(1, 3, 40), billboard: { pixelSize: 18, color: paint("#ff5ad1") }, label: tag("图标"), properties: { kind: "billboard" } },
    { id: "mark-label", name: "文字", position: at(2, 3, 46), label: tag("文字"), properties: { kind: "label" } },
    {
      id: "mark-polyline", name: "折线", label: tag("折线"), properties: { kind: "polyline" },
      polyline: {
        positions: [
          Cartesian3.fromDegrees(lineLon - 0.00032, lineLat - 0.00018, 30),
          Cartesian3.fromDegrees(lineLon, lineLat + 0.00016, 48),
          Cartesian3.fromDegrees(lineLon + 0.00032, lineLat - 0.00012, 30),
        ],
        width: 4,
        material: paint("#3dff9a"),
      },
    },
    {
      id: "mark-polygon", name: "多边形", label: tag("多边形"), properties: { kind: "polygon" },
      polygon: { hierarchy: { positions: square(polyLon, polyLat, 28, 0.0003, 0.00022) }, ...surface("#3d8dff88") },
    },
    {
      id: "mark-hole", name: "带洞", label: tag("带洞"), properties: { kind: "polygon-hole" },
      polygon: {
        hierarchy: {
          positions: square(holeLon, holeLat, 28, 0.00032, 0.00024),
          holes: [square(holeLon, holeLat, 28, 0.00012, 0.00008)],
        },
        ...surface("#7dff6a88"),
      },
    },
    {
      id: "mark-extrude", name: "拉伸面", label: tag("拉伸面"), properties: { kind: "extruded-polygon" },
      polygon: {
        hierarchy: { positions: square(extrudeLon, extrudeLat, 20, 0.00028, 0.0002) },
        extrudedHeight: 72,
        ...surface("#ff664488"),
      },
    },
    {
      id: "mark-rectangle", name: "矩形", label: tag("矩形"), properties: { kind: "rectangle" },
      rectangle: {
        coordinates: Rectangle.fromDegrees(rectLon - 0.00028, rectLat - 0.0002, rectLon + 0.00028, rectLat + 0.0002),
        height: 28,
        ...surface("#3dd6c688"),
      },
    },
    {
      id: "mark-rectangle-extrude", name: "拉伸矩形", label: tag("拉伸矩形"), properties: { kind: "extruded-rectangle" },
      rectangle: {
        coordinates: Rectangle.fromDegrees(rect2Lon - 0.00028, rect2Lat - 0.0002, rect2Lon + 0.00028, rect2Lat + 0.0002),
        height: 22,
        extrudedHeight: 68,
        ...surface("#8b6cff88"),
      },
    },
    {
      id: "mark-circle", name: "圆", position: at(1, 1, 30), label: tag("圆"), properties: { kind: "circle" },
      circle: { radius: 26, height: 30, ...surface("#ffe14d88") },
    },
    {
      id: "mark-ellipse", name: "椭圆", position: at(2, 1, 30), label: tag("椭圆"), properties: { kind: "ellipse" },
      ellipse: { semiMajorAxis: 34, semiMinorAxis: 16, rotation: 0.6, height: 30, ...surface("#ff9a3d88") },
    },
    {
      id: "mark-box", name: "盒体", position: at(3, 1, 36), label: tag("盒体"), properties: { kind: "box" },
      box: { dimensions: { x: 24, y: 16, z: 14 }, ...surface("#49e0ffcc") },
    },
    {
      id: "mark-cylinder", name: "圆柱", position: at(0, 0, 36), label: tag("圆柱"), properties: { kind: "cylinder" },
      cylinder: { length: 22, topRadius: 9, bottomRadius: 9, ...surface("#ff4d6acc") },
    },
    {
      id: "mark-cone", name: "圆锥", position: at(1, 0, 38), label: tag("圆锥"), properties: { kind: "cone" },
      cylinder: { length: 26, topRadius: 0, bottomRadius: 12, ...surface("#ffb020cc") },
    },
    {
      id: "mark-ellipsoid", name: "椭球", position: at(2, 0, 36), label: tag("椭球"), properties: { kind: "ellipsoid" },
      ellipsoid: { radii: { x: 14, y: 9, z: 9 }, ...surface("#c7f54acc") },
    },
  ];
}

/** 在当前 Viewer 上载入全部矢量与标注。点击已加载对象时高亮。 */
export function mountVectorCatalog(viewer) {
  let vectors = null;
  let disposed = false;
  let handler = null;

  function collections() {
    return [viewer.entities, vectors?.entities].filter(Boolean);
  }

  function findOwned(id) {
    for (const collection of collections()) {
      const entity = collection.getById(id);
      if (entity) return { entity, collection };
    }
    return null;
  }

  async function frame() {
    await viewer.camera.flyTo({
      destination: Cartesian3.fromDegrees(view.lon, view.lat, view.rangeM),
      duration: 1.2,
    });
  }

  async function loadVectors() {
    if (vectors && !vectors.isDestroyed() && vectors.entities.length > 0) return vectors;
    const source = await GeoJsonDataSource.load(catalogGeoJson(), { name: "全部矢量" });
    if (disposed) return source;
    await viewer.dataSources.add(source);
    if (disposed) {
      await viewer.dataSources.remove(source, true).catch(() => undefined);
      return source;
    }
    vectors = source;
    return vectors;
  }

  async function loadMarks() {
    const marks = markCatalog();
    if (viewer.entities.length === marks.length) return viewer.entities.values();
    if (viewer.entities.length) await viewer.entities.removeAll();
    if (disposed) return [];
    const result = await viewer.entities.batch(marks.map((entity) => ({ operation: "add", id: entity.id, entity })));
    const failed = result.results
      .map((item, index) => (item.ok === true ? "" : `${marks[index].name}:${item.error || "失败"}`))
      .filter(Boolean);
    if (failed.length) throw new Error(failed.join("；"));
    return viewer.entities.values();
  }

  const canvas = viewer.scene.canvas;
  if (canvas) {
    handler = new ScreenSpaceEventHandler(canvas);
    handler.setInputAction(async (event) => {
      if (disposed) return;
      try {
        const hit = await viewer.scene.pick(event.position);
        const owned = hit?.object ? findOwned(hit.object.id) : null;
        if (owned) await owned.collection.highlight(owned.entity);
      } catch (error) {
        console.error(error);
      }
    }, ScreenSpaceEventType.LEFT_CLICK);
  }

  const boot = (async () => {
    const notes = [];
    let vectorCount = 0;
    let markCount = 0;
    try {
      const source = await loadVectors();
      if (disposed) return { vectorCount, markCount };
      vectorCount = source.entities.length;
      if (source.loadDiagnostics.length) {
        console.warn(`跳过 ${source.loadDiagnostics.length} 个矢量要素`);
      }
    } catch (error) {
      notes.push(`矢量未完成：${error.message}`);
    }
    try {
      const entities = await loadMarks();
      if (disposed) return { vectorCount, markCount };
      markCount = entities.length;
    } catch (error) {
      notes.push(`标注未完成：${error.message}`);
    }
    try {
      if (!disposed) await frame();
    } catch (error) {
      notes.push(error.message);
    }
    if (notes.length) console.error(notes.join("，"));
    return { vectorCount, markCount, error: notes.join("，") };
  })();

  return {
    destroy() {
      disposed = true;
      handler?.destroy();
      handler = null;
      const current = vectors;
      vectors = null;
      if (current && !current.isDestroyed()) {
        viewer.dataSources.remove(current, true).catch(() => undefined);
      }
      if (viewer.entities?.length) {
        viewer.entities.removeAll().catch(() => undefined);
      }
      return boot.catch(() => undefined);
    },
    ready: boot,
  };
}
