#pragma once
#include "error.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace geocloud {

enum class EntityKind {
  Point,
  Billboard,
  Label,
  Polyline,
  Polygon,
  Model,
  Rectangle,
  Ellipse,
  Box,
  Cylinder,
  Ellipsoid,
  Unknown
};

enum class HeightMode {
  Absolute,
  ClampToTerrain,
  RelativeToTerrain
};

enum class EntityScope {
  Shared,  // 对所有会话可见（偏只读共享内容）
  Session  // 仅某一会话私有（选择/高亮等多属会话级）
};

struct Vec3d {
  double x = 0, y = 0, z = 0;
};

struct EntityStyle {
  std::string color = "#FFFFFF";
  double opacity = 1.0;
  double width = 1.0;
  double scale = 1.0;
};

struct Entity {
  std::string id;
  std::string name;
  EntityKind kind = EntityKind::Point;
  EntityScope scope = EntityScope::Shared;
  std::string sessionId; // scope==Session 时填写
  std::string layerId;
  bool visible = true;
  HeightMode heightMode = HeightMode::Absolute;
  // 地理坐标 (lon, lat, heightM)，用于 Point/Label/Billboard/Model 锚点。
  double lon = 0, lat = 0, heightM = 0;
  // heading、pitch、roll，弧度。零姿态时模型局部 +X 朝东、+Y 朝北、+Z 朝上。
  Vec3d orientation{};
  Vec3d scale{1, 1, 1};
  // Polyline/Polygon/Rectangle/Ellipse：lon/lat/h 交错三元组。矩形和椭圆同时保留原始参数。
  std::vector<double> positions;
  std::vector<double> topHeights; // 与顶点一一对应的顶面椭球高；空表示没有拉伸
  double west = 0, south = 0, east = 0, north = 0; // 矩形范围，度
  double rotation = 0; // 矩形/椭圆绕中心的旋转，弧度
  bool hasExtrusion = false;
  double extrudedHeight = 0; // 绝对模式是顶面椭球高；贴地时是相对底面的厚度（米）
  Vec3d dimensions{0, 0, 0}; // 椭圆半轴；盒体边长；圆柱 length/bottomRadius/topRadius；椭球半径
  bool fill = true;
  std::string modelDatasetId; // Model：会话资源编号，不是 URL 或文件路径
  std::string modelPath;      // 服务端按资源编号解析出的本地文件，不接受客户端直传
  std::string labelText;
  EntityStyle style{};
  std::unordered_map<std::string, std::string> properties;
  // 以下字段是实时实体协议使用的身份与几何补充。场景文件未写这些字段时保持默认值。
  std::string collectionId;
  std::string featureId;
  int partIndex = 0;
  std::vector<std::uint32_t> ringCounts;
  std::string propertiesJson;
  double pixelSize = 12;
  bool widthIsPixels = false;
  bool outline = true;
  std::string outlineColor = "#FFFFFF";
  std::string labelFont;
  uint64_t revision = 1;
};

inline const char* toString(EntityKind k) {
  switch (k) {
    case EntityKind::Point: return "Point";
    case EntityKind::Billboard: return "Billboard";
    case EntityKind::Label: return "Label";
    case EntityKind::Polyline: return "Polyline";
    case EntityKind::Polygon: return "Polygon";
    case EntityKind::Model: return "Model";
    case EntityKind::Rectangle: return "Rectangle";
    case EntityKind::Ellipse: return "Ellipse";
    case EntityKind::Box: return "Box";
    case EntityKind::Cylinder: return "Cylinder";
    case EntityKind::Ellipsoid: return "Ellipsoid";
    default: return "Unknown";
  }
}

inline EntityKind entityKindFromString(const std::string& s) {
  if (s == "Point") return EntityKind::Point;
  if (s == "Billboard") return EntityKind::Billboard;
  if (s == "Label") return EntityKind::Label;
  if (s == "Polyline") return EntityKind::Polyline;
  if (s == "Polygon") return EntityKind::Polygon;
  if (s == "Model") return EntityKind::Model;
  if (s == "Rectangle") return EntityKind::Rectangle;
  if (s == "Ellipse") return EntityKind::Ellipse;
  if (s == "Box") return EntityKind::Box;
  if (s == "Cylinder") return EntityKind::Cylinder;
  if (s == "Ellipsoid") return EntityKind::Ellipsoid;
  return EntityKind::Unknown;
}

inline const char* toString(HeightMode m) {
  switch (m) {
    case HeightMode::ClampToTerrain: return "ClampToTerrain";
    case HeightMode::RelativeToTerrain: return "RelativeToTerrain";
    default: return "Absolute";
  }
}

inline HeightMode heightModeFromString(const std::string& s) {
  if (s == "ClampToTerrain") return HeightMode::ClampToTerrain;
  if (s == "RelativeToTerrain") return HeightMode::RelativeToTerrain;
  return HeightMode::Absolute;
}

class EntityCollection {
public:
  Status add(Entity e, Entity& out);
  Status update(const Entity& e);
  Status remove(const std::string& id);
  Status get(const std::string& id, Entity& out) const;
  std::vector<Entity> list(EntityScope scopeFilter, const std::string& sessionId = {}) const;
  std::vector<Entity> queryByLayer(const std::string& layerId) const;
  std::vector<Entity> queryByCollection(const std::string& collectionId) const;
  std::vector<Entity> listAll() const;
  Status setVisible(const std::string& id, bool visible);
  Status batchUpdate(const std::vector<Entity>& entities, uint64_t timestampMs);
  void clear();

  uint64_t revision() const { return revision_; }
  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }
  size_t size() const { return items_.size(); }

private:
  std::unordered_map<std::string, Entity> items_;
  uint64_t revision_ = 0;
  bool dirty_ = false;
  uint64_t nextId_ = 1;

  void bump();
};

} // namespace geocloud
