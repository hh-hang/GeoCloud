#pragma once

#include "video_backend.h"

#ifdef GEOCLOUD_HAS_AMF

std::unique_ptr<IVideoBackend> createAmfBackend();

#endif
