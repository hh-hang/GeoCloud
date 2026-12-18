#pragma once

#include "video_backend.h"

#ifdef GEOCLOUD_HAS_NVENC

std::unique_ptr<IVideoBackend> createNvencBackend();

#endif
