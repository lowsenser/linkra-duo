#include "web_ui.h"

#include <cstring>

namespace webui {

const Asset* find(const char* path) {
    for (size_t i = 0; i < kAssetCount; i++)
        if (strcmp(kAssets[i].path, path) == 0) return &kAssets[i];
    return nullptr;
}

}  // namespace webui
