#include "geocloud/entity.hpp"

namespace geocloud {

void EntityCollection::bump() {
  ++revision_;
  dirty_ = true;
}

Status EntityCollection::add(Entity e, Entity& out) {
  if (e.id.empty()) {
    e.id = "ent-" + std::to_string(nextId_++);
  }
  if (items_.count(e.id)) return Fail(ErrorCode::InvalidArgument, "entity id exists");
  if (e.scope == EntityScope::Session && e.sessionId.empty()) {
    return Fail(ErrorCode::InvalidArgument, "session entity requires sessionId");
  }
  if (e.kind == EntityKind::Unknown) return Fail(ErrorCode::InvalidArgument, "unknown entity kind");
  if (e.kind == EntityKind::Model && e.modelDatasetId.empty()) {
    return Fail(ErrorCode::InvalidArgument, "Model requires modelDatasetId");
  }
  e.revision = 1;
  items_[e.id] = e;
  bump();
  out = items_[e.id];
  return Ok();
}

Status EntityCollection::update(const Entity& e) {
  auto it = items_.find(e.id);
  if (it == items_.end()) return Fail(ErrorCode::InvalidArgument, "entity not found");
  Entity next = e;
  next.revision = it->second.revision + 1;
  it->second = next;
  bump();
  return Ok();
}

Status EntityCollection::remove(const std::string& id) {
  if (!items_.erase(id)) return Fail(ErrorCode::InvalidArgument, "entity not found");
  bump();
  return Ok();
}

Status EntityCollection::get(const std::string& id, Entity& out) const {
  auto it = items_.find(id);
  if (it == items_.end()) return Fail(ErrorCode::InvalidArgument, "entity not found");
  out = it->second;
  return Ok();
}

std::vector<Entity> EntityCollection::list(EntityScope scopeFilter, const std::string& sessionId) const {
  std::vector<Entity> out;
  out.reserve(items_.size());
  for (const auto& kv : items_) {
    const auto& e = kv.second;
    if (e.scope != scopeFilter) continue;
    if (scopeFilter == EntityScope::Session && !sessionId.empty() && e.sessionId != sessionId) continue;
    out.push_back(e);
  }
  return out;
}

std::vector<Entity> EntityCollection::queryByLayer(const std::string& layerId) const {
  std::vector<Entity> out;
  for (const auto& kv : items_) {
    if (kv.second.layerId == layerId) out.push_back(kv.second);
  }
  return out;
}

std::vector<Entity> EntityCollection::queryByCollection(const std::string& collectionId) const {
  std::vector<Entity> out;
  for (const auto& kv : items_) {
    if (kv.second.collectionId == collectionId) out.push_back(kv.second);
  }
  return out;
}

std::vector<Entity> EntityCollection::listAll() const {
  std::vector<Entity> out;
  out.reserve(items_.size());
  for (const auto& kv : items_) out.push_back(kv.second);
  return out;
}

Status EntityCollection::setVisible(const std::string& id, bool visible) {
  auto it = items_.find(id);
  if (it == items_.end()) return Fail(ErrorCode::InvalidArgument, "entity not found");
  it->second.visible = visible;
  ++it->second.revision;
  bump();
  return Ok();
}

void EntityCollection::clear() {
  if (items_.empty()) return;
  items_.clear();
  bump();
}

Status EntityCollection::batchUpdate(const std::vector<Entity>& entities, uint64_t /*timestampMs*/) {
  for (const auto& e : entities) {
    auto it = items_.find(e.id);
    if (it == items_.end()) return Fail(ErrorCode::InvalidArgument, "batch missing id=" + e.id);
    Entity next = e;
    next.revision = it->second.revision + 1;
    it->second = next;
  }
  bump();
  return Ok();
}

} // namespace geocloud
