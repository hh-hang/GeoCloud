#pragma once
#include <string>

namespace tileset {

// GLB JSON 含 KHR_draco_mesh_compression 时为真。
bool glbMentionsDraco(const std::string& glbPath);

// 展开全部 Draco primitive 为未压缩 accessor；写新 GLB。
// 返回 outPath。输入无 Draco 则复制到 outPath。
// I/O 或解码失败抛异常。
std::string expandDracoGlb(const std::string& glbPath, const std::string& outPath);

// 源旁缓存展开："<path>.undraco.glb"（源更新则重建）。
std::string expandDracoGlbCached(const std::string& glbPath);

} // namespace tileset
