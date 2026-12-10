#pragma once

#include <memory>

#include "java/Type.h"
#include <string>

class BufferedImage;

std::unique_ptr<BufferedImage> legacyPreparePanoramaForUpload(
    const std::string &name, std::unique_ptr<BufferedImage> image);

// The size legacyPreparePanoramaForUpload() would resample a sourceWidth x
// sourceHeight image called `name` to; false when it leaves that image alone.
// Lets the DSi decoder produce that size directly (dsi/java/DsiPngStream.h)
// instead of decoding the whole photo first.
bool legacyPanoramaTargetSize(const std::string &name, int_t sourceWidth, int_t sourceHeight,
    int_t &targetWidth, int_t &targetHeight);
