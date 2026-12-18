#include "sse_selector.h"

namespace tileset {
namespace {

bool ready(const TileNode& n, const std::unordered_set<std::string>& r){
  return n.contentUri.empty() || r.count(n.contentUri)>0;
}

bool frustumCulled(const TileNode& n, const ViewParams& view){
  if(!n.bv.valid)return false;
  const Vec3d center{n.bv.box[0], n.bv.box[1], n.bv.box[2]};
  const Vec3d to=center-view.eye;
  const double dist=length(to);
  if(dist<=1e-9)return false;
  if(view.maxInterestDistance>0 && dist>view.maxInterestDistance)return true;

  const Vec3d fwd=normalize(view.forward);
  Vec3d up{0,0,1};
  Vec3d right=cross(fwd, up);
  if(length(right)<=1e-9){
    up={0,1,0};
    right=cross(fwd, up);
  }
  right=normalize(right);
  up=normalize(cross(right, fwd));

  const double forwardComp=dot(to, fwd);
  if(forwardComp<=0)return true;

  const double vHalf=view.vfovDeg*3.14159265358979323846/360.0;
  const double aspect=std::max(1.0, static_cast<double>(view.widthPx)/std::max(1, view.heightPx));
  const double hHalf=std::atan(std::tan(vHalf)*aspect);
  const double horiz=std::atan2(std::abs(dot(to, right)), forwardComp);
  const double vert=std::atan2(std::abs(dot(to, up)), forwardComp);
  return horiz>hHalf || vert>vHalf;
}

void pushContent(const std::shared_ptr<TileNode>& n, const std::unordered_set<std::string>& r, SelectResult& out){
  if(!n||n->contentUri.empty())return;
  out.demand.push_back(n);
  if(ready(*n, r))out.visible.push_back(n);
}

// 本节点在细化 LOD 可显示时为真（子节点可见路径正常）。
bool walk(const std::shared_ptr<TileNode>& n, const ViewParams& view,
          const std::unordered_set<std::string>& r, SelectResult& out){
  if(!n)return true;
  ++out.visited;
  const double dist=std::max(1e-3, distanceToBox(n->bv, view.eye));
  const double sse=screenSpaceError(n->geometricError, dist, view);
  const bool wantRefine=sse>view.sseThreshold && !n->children.empty();

  if(!wantRefine){
    pushContent(n, r, out);
    return ready(*n, r);
  }

  if(n->refine==Refine::Add){
    pushContent(n, r, out);
    bool ok=ready(*n, r);
    const bool cullSiblings=n->children.size()>1;
    for(auto& c:n->children){
      if(!c)continue;
      if(cullSiblings&&frustumCulled(*c, view))continue;
      if(!walk(c, view, r, out))ok=false;
    }
    return ok;
  }

  // REPLACE：尝试兴趣内子节点；遍历子节点全成功前保留父节点。
  // 仅多兄弟时剔除（单子女链保留至外链 tileset）。
  SelectResult childOut;
  childOut.visited=0;
  bool childrenOk=true;
  int walked=0;
  const bool cullSiblings=n->children.size()>1;
  for(auto& c:n->children){
    if(!c)continue;
    if(cullSiblings&&frustumCulled(*c, view))continue;
    ++walked;
    if(!walk(c, view, r, childOut))childrenOk=false;
  }
  out.visited+=childOut.visited;
  if(walked==0){
    // 子节点皆不在兴趣内 → 保留父内容。
    pushContent(n, r, out);
    return ready(*n, r);
  }
  if(childrenOk){
    out.demand.insert(out.demand.end(), childOut.demand.begin(), childOut.demand.end());
    out.visible.insert(out.visible.end(), childOut.visible.begin(), childOut.visible.end());
    return true;
  }
  // 优先父回退，使有界渐进加载在深叶需求占满预算前能显示内容。
  pushContent(n, r, out);
  out.demand.insert(out.demand.end(), childOut.demand.begin(), childOut.demand.end());
  return ready(*n, r);
}

} // namespace

SelectResult selectTiles(const Tileset& ts, const ViewParams& view,
                         const std::unordered_set<std::string>& renderableContentUris){
  SelectResult out;
  if(ts.root)walk(ts.root, view, renderableContentUris, out);
  return out;
}

} // namespace tileset
