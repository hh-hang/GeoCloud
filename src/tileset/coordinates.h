#pragma once
#include "tileset_types.h"
#include <array>
#include <cmath>

namespace tileset {

struct Vec3d { double x=0,y=0,z=0; };

inline Vec3d operator+(const Vec3d& a, const Vec3d& b){ return {a.x+b.x, a.y+b.y, a.z+b.z}; }
inline Vec3d operator-(const Vec3d& a, const Vec3d& b){ return {a.x-b.x, a.y-b.y, a.z-b.z}; }
inline Vec3d operator*(const Vec3d& v, double s){ return {v.x*s, v.y*s, v.z*s}; }
inline double dot(const Vec3d& a, const Vec3d& b){ return a.x*b.x + a.y*b.y + a.z*b.z; }
inline double length(const Vec3d& v){ return std::sqrt(dot(v, v)); }
inline Vec3d normalize(const Vec3d& v){
  const double len=length(v);
  if(len<=1e-9) return {0,1,0};
  return {v.x/len, v.y/len, v.z/len};
}
inline Vec3d cross(const Vec3d& a, const Vec3d& b){
  return {
    a.y*b.z-a.z*b.y,
    a.z*b.x-a.x*b.z,
    a.x*b.y-a.y*b.x
  };
}

inline Vec3d transformPoint(const std::array<double,16>& m, const Vec3d& p){
  // 列主序 4x4（3D Tiles / glTF）。
  return {
    m[0]*p.x+m[4]*p.y+m[8]*p.z+m[12],
    m[1]*p.x+m[5]*p.y+m[9]*p.z+m[13],
    m[2]*p.x+m[6]*p.y+m[10]*p.z+m[14]
  };
}

inline Vec3d translationOf(const std::array<double,16>& m){
  return {m[12], m[13], m[14]};
}

// 眼点到 OBB 距离（近似：到中心距减包围球半径）。
inline double distanceToBox(const BoundingBox& b, const Vec3d& eye){
  if(!b.valid)return 0;
  Vec3d c{b.box[0], b.box[1], b.box[2]};
  // 半轴长度。
  auto len=[](double x,double y,double z){return std::sqrt(x*x+y*y+z*z);};
  double hx=len(b.box[3],b.box[4],b.box[5]);
  double hy=len(b.box[6],b.box[7],b.box[8]);
  double hz=len(b.box[9],b.box[10],b.box[11]);
  double r=std::sqrt(hx*hx+hy*hy+hz*hz);
  double dx=eye.x-c.x, dy=eye.y-c.y, dz=eye.z-c.z;
  double d=std::sqrt(dx*dx+dy*dy+dz*dz);
  return std::max(0.0, d-r);
}

struct ViewParams {
  Vec3d eye;          // in same space as tile bounding volumes (typically tileset-local)
  Vec3d forward{0,1,0};
  int heightPx=720;
  int widthPx=1280;
  double vfovDeg=60;
  double sseThreshold=16; // pixels
  // 除视锥剔除外的可选距离门。
  double maxInterestDistance=0;
};

// 经典 SSE ≈ geometricError * height / (distance * 2 * tan(vfov/2))
inline double screenSpaceError(double geometricError, double distance, const ViewParams& v){
  if(distance<=1e-6)return 1e12;
  const double vfov=v.vfovDeg*3.14159265358979323846/180.0;
  const double sse=geometricError*static_cast<double>(v.heightPx)/(distance*2.0*std::tan(vfov*0.5));
  return sse;
}

} // namespace tileset
