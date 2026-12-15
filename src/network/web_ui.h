#pragma once
// Web UI embedded in the firmware (since 0.8.1). The table is generated from data/
// by scripts/embed_web.py before every build (src/network/web_ui_data.cpp, not in git).
// Firmware and UI are always the same build: an online update replaces both, a
// rollback returns both.

#include <cstddef>
#include <cstdint>

namespace webui {

struct Asset {
    const char* path;        // "/index.html", "/assets/index-ab12.js"
    const char* type;        // Content-Type
    bool gzip;               // body is gzip-compressed (Content-Encoding: gzip)
    const uint8_t* data;     // in flash
    size_t len;
};

extern const Asset kAssets[];
extern const size_t kAssetCount;
extern const char* const kBuildId;   // short content hash, used as ETag of index.html

const Asset* find(const char* path);

}  // namespace webui
