#pragma once
#include <string>
#include <filesystem>

namespace sdk::Resources {
    bool LoadPaletteTexture(std::string path);
    int AppendTextureFrame(const std::string& texturePath, const std::string& imagePath, int chunkSize);
    bool LoadIconFrame(int& frame, const std::string& texturePath, const std::filesystem::path& folder, int size);
}
