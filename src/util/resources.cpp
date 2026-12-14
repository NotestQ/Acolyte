#include <Acolyte/resources.h>
#include <Acolyte/logger.h>
#include <Acolyte/utils.h>
#include "resource_cache.h"
#include <sdk_registry.h>
#include <windows.h>
#include <safetyhook.hpp>
#include <algorithm>

static Logger textureLogger("Acolyte");
static const uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
std::unordered_map<std::string, TextureData> TextureDataMap;

namespace sdk::Resources {
    static std::string NormalizeTexturePath(std::string path) {
        std::replace(path.begin(), path.end(), '\\', '/');
        return path;
    }

    bool InitTextureData(const std::string& texturePath, int chunkSize) {
        if (!ResourcesInitialized || chunkSize <= 0) {
            textureLogger.LogError("Cannot initialize texture before resources are ready or with an invalid chunk size: " + texturePath);
            return false;
        }

        std::string key = NormalizeTexturePath(texturePath);
        auto existing = TextureDataMap.find(key);
        if (existing != TextureDataMap.end() && !existing->second.images.empty()) {
            auto size = existing->second.images.front().m_size;
            if (size.x != chunkSize || size.y != chunkSize) {
                textureLogger.LogError("Texture already initialized with a different chunk size: " + key);
                return false;
            }
            return true;
        }

        sf::Texture* texture = GetTexture(key, false);
        if (!texture) {
            textureLogger.LogError("Texture not found: " + key);
            return false;
        }

        sf::Image image{};
        CopyToImage(texture, &image);
        if (image.m_size.x == 0 || image.m_size.y == 0 ||
            image.m_size.x % chunkSize != 0 || image.m_size.y % chunkSize != 0) {
            textureLogger.LogError("Texture dimensions must be multiples of the chunk size: " + key);
            return false;
        }

        auto& data = TextureDataMap[key];
        data.texture = *texture;
        data.images = SeparateImageChunks(image, chunkSize);
        data.originalFrames = static_cast<int>(data.images.size());
        return true;
    }

    static void ReplaceTexture(TextureData& data, sf::Texture& texture) {
        if (data.ownsTexture) TextureDestructor(&data.texture);
        data.texture = texture;
        data.ownsTexture = true;
    }

    bool LoadPaletteTexture(std::string path) {
        sf::Texture texture{};
        TextureConstructor(&texture);
        sf::Rect<int> rect{};
        if (!LoadTextureFromFile(&texture, &path, &rect)) {
            TextureDestructor(&texture);
            return false;
        }
        auto& data = TextureDataMap[NormalizeTexturePath(path)];
        ReplaceTexture(data, texture);
        data.images.clear();
        data.originalFrames = 0;
        return true;
    }

    int AppendTextureFrame(const std::string& texturePath, const std::string& imagePath, int chunkSize) {
        if (!ResourcesInitialized || chunkSize <= 0) {
            textureLogger.LogError("Cannot append texture image before resources are ready or with an invalid chunk size: " + texturePath);
            return -1;
        }

        sf::Image image{};
        std::string path = imagePath;
        if (!LoadImageFromFile(&image, &path)) {
            textureLogger.LogError("Failed to load texture image: " + imagePath);
            return -1;
        }
        if (image.m_size.x != chunkSize || image.m_size.y != chunkSize) {
            textureLogger.LogError("Image dimensions must match the chunk size: " + imagePath);
            return -1;
        }

        std::string key = NormalizeTexturePath(texturePath);
        if (!InitTextureData(key, chunkSize))
            return -1;

        auto& data = TextureDataMap.at(key);
        data.images.push_back(std::move(image));
        sf::Image stitchedImage = StitchImageChunks(data.images, data.texture.m_size.x, chunkSize);

        sf::Texture texture{};
        TextureConstructor(&texture);
        sf::Rect<int> rect{};
        if (!LoadTextureFromImage(&texture, &stitchedImage, &rect)) {
            TextureDestructor(&texture);
            data.images.pop_back();
            textureLogger.LogError("Failed to update texture: " + key);
            return -1;
        }

        ReplaceTexture(data, texture);
        return static_cast<int>(data.images.size()) - 1;
    }

    bool AppendTextureImage(const std::string& texturePath, const std::string& imagePath, int chunkSize) {
        return AppendTextureFrame(texturePath, imagePath, chunkSize) >= 0;
    }

    bool LoadIconFrame(int& frame, const std::string& texturePath, const std::filesystem::path& folder, int size) {
        int added = AppendTextureFrame(texturePath, (folder / "icon.png").string(), size);
        if (added < 0) return false;
        frame = added;
        return true;
    }

    std::vector<sf::Image> SeparateImageChunks(sf::Image& image, int chunkSize) {
        std::vector<sf::Image> returnVector;
        unsigned int columns = image.m_size.x / chunkSize;
        unsigned int rows = image.m_size.y / chunkSize;
        size_t rowBytes = size_t(chunkSize) * 4;
        returnVector.reserve(columns * rows);

        for (unsigned int row = 0; row < rows; row++) {
            for (unsigned int column = 0; column < columns; column++) {
                auto& chunk = returnVector.emplace_back();
                chunk.m_size = sf::Vector2<uint>(chunkSize, chunkSize);
                chunk.m_pixels.resize(rowBytes * chunkSize);
                for (int y = 0; y < chunkSize; y++) {
                    auto from = ((row * chunkSize + y) * image.m_size.x + column * chunkSize) * 4;
                    std::copy_n(image.m_pixels.data() + from, rowBytes, chunk.m_pixels.data() + y * rowBytes);
                }
            }
        }

        //textureLogger.LogDebug("Image separated into " + std::to_string(returnVector.size()) + " chunks...");
        return returnVector;
    }

    sf::Image StitchImageChunks(const std::vector<sf::Image>& images, int width, int chunkSize) {
        sf::Image returnImage;

        unsigned int xChunks = width / chunkSize;
        unsigned int yChunks = (images.size() + xChunks - 1) / xChunks;
        unsigned int stitchHeight = yChunks * chunkSize;

        returnImage.m_size = sf::Vector2<uint>(width, stitchHeight);
        returnImage.m_pixels.resize(width * stitchHeight * 4, 0);
        //textureLogger.LogDebug("Stitching " + std::to_string(images.size()) +
        //    ((images.size() > 1) ? " chunks" : " chunk") + " into one " +
        //    std::to_string(width) + " by " + std::to_string(stitchHeight) + " image");
        
        for (unsigned int idx = 0; idx < images.size(); ++idx) {
            const sf::Image& chunk = images[idx];
            unsigned int left = (idx % xChunks) * chunkSize;
            unsigned int top = (idx / xChunks) * chunkSize;
            for (unsigned int y = 0; y < chunk.m_size.y; y++) {
                auto to = ((top + y) * width + left) * 4;
                auto bytes = chunk.m_size.x * 4;
                std::copy_n(chunk.m_pixels.data() + y * bytes, bytes, returnImage.m_pixels.data() + to);
            }
        }

        return returnImage;
    }

    void RefreshSpriteTexture(Sprite& sprite, int frame) {
        auto data = TextureDataMap.find(NormalizeTexturePath(sprite.m_textureName));
        if (data == TextureDataMap.end()) return;
        if (sprite.texture == &data->second.texture && frame < sprite.numFrames) return;

        // A menu created before the new frame was added can still have the old texture or frame count
        sprite.texture = nullptr;
        sprite.numFrames = -1;
        LoadSpriteTexture(&sprite);
    }

	CopyToImageFn CopyToImage = nullptr;
	LoadImageFromFileFn LoadImageFromFile = nullptr;
	LoadTextureFromImageFn LoadTextureFromImage = nullptr;
	SaveImageToFileFn SaveImageToFile = nullptr;
	TextureConstructorFn TextureConstructor = nullptr;
	TextureDestructorFn TextureDestructor = nullptr;
	LoadTextureFromFileFn LoadTextureFromFile = nullptr;
	GetTextureFn GetTexture = nullptr;
	LoadSpriteTextureFn LoadSpriteTexture = nullptr;
    GetTextureFn pOriginalGetTexture = nullptr;
    
    bool ResourcesInitialized = false;
    sigslot::signal<> OnResourceInitialized;

    static sf::Texture* __cdecl GetTextureDetour(std::string filePath, bool param_2) {
        // Spammy but useful, maybe when we get debug levels
        //textureLogger.LogDebug("Requested path: " + filePath + " " + std::to_string(param_2));
        std::string key = NormalizeTexturePath(filePath);
        auto texture = TextureDataMap.find(key);
        if (texture != TextureDataMap.end()) {
            //textureLogger.LogWarning("File path present, returning from texture data map...");
            return &texture->second.texture;
        }

        return pOriginalGetTexture(filePath, param_2);
    }

    void resourceInitializedDetour(SafetyHookContext& ctx) {
        textureLogger.LogWarning("Resources initialized!");
        ResourcesInitialized = true;
        sdk::Resources::OnResourceInitialized();
    }

    static void InitVaganteUtils() {
		textureLogger.LogDebug("Initializing VaganteUtils...");

		CopyToImage = reinterpret_cast<CopyToImageFn>(moduleBaseAddress + 0x4169E0);
		TextureDestructor = reinterpret_cast<TextureDestructorFn>(moduleBaseAddress + 0x4167F0);
		LoadImageFromFile = reinterpret_cast<LoadImageFromFileFn>(moduleBaseAddress + 0x4184E0);
		LoadTextureFromImage = reinterpret_cast<LoadTextureFromImageFn>(moduleBaseAddress + 0x4173D0);
		SaveImageToFile = reinterpret_cast<SaveImageToFileFn>(moduleBaseAddress + 0x418520);
		TextureConstructor = reinterpret_cast<TextureConstructorFn>(moduleBaseAddress + 0x416730);
		LoadTextureFromFile = reinterpret_cast<LoadTextureFromFileFn>(moduleBaseAddress + 0x417350);
		GetTexture = reinterpret_cast<GetTextureFn>(moduleBaseAddress + 0x34CB20);
		LoadSpriteTexture = reinterpret_cast<LoadSpriteTextureFn>(moduleBaseAddress + 0x3B9F00);

        Utils::CreateHook(reinterpret_cast<void*>(GetTexture), &GetTextureDetour, reinterpret_cast<void**>(&pOriginalGetTexture));

        static SafetyHookMid resourceInitializedHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x33CA41), resourceInitializedDetour); // Main after line 670

		textureLogger.LogDebug("VaganteUtils initialized!");
	}

	SDK_REGISTER(InitVaganteUtils);
}
