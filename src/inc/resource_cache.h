#pragma once
#include <string>

namespace sdk::Resources {
    bool LoadPaletteTexture(std::string path);
    int AppendTextureFrame(const std::string& texturePath, const std::string& imagePath, int chunkSize);
}
