#pragma once
#include <Vagante/sfml.h>
#include <Vagante/graphic.h>
#include <Acolyte/exports.h>
#include <sigslot/signal.hpp>
#include <unordered_map>
#include <string>

struct TextureData {
	sf::Texture texture{};
	std::vector<sf::Image> images;
	bool ownsTexture = false; // InitTextureData can still be using Vagante's texture
	int originalFrames = 0;
};
ACOLYTE_API extern std::unordered_map<std::string, TextureData> TextureDataMap;

namespace sdk::Resources {
	std::vector<sf::Image> SeparateImageChunks(sf::Image& image, int chunkSize);
	sf::Image StitchImageChunks(const std::vector<sf::Image>& images, int width, int chunkSize);

	// Call from OnResourceInitialized or UI::OnStep
	// Calling InitTextureData again keeps any frames you've added
	ACOLYTE_API bool InitTextureData(const std::string& texturePath, int chunkSize);
	// Appends a chunkSize by chunkSize frame and keeps the original sheet width
	ACOLYTE_API bool AppendTextureImage(const std::string& texturePath, const std::string& imagePath, int chunkSize);
	// Call before selecting an added frame on a sprite that already loaded the sheet
	ACOLYTE_API void RefreshSpriteTexture(Sprite& sprite, int frame);

	using CopyToImageFn = sf::Image* (__thiscall*)(sf::Texture* textureThis, sf::Image* __return_storage_ptr__);
	using LoadImageFromFileFn = bool(__thiscall*)(sf::Image* imageThis, std::string* path);
	using LoadTextureFromImageFn = bool(__thiscall*)(sf::Texture* textureThis, sf::Image* param_1, sf::Rect<int>* param_2);
	using SaveImageToFileFn = bool(__thiscall*)(sf::Image* imageThis, std::string* param_1);
	using TextureConstructorFn = sf::Texture* (__thiscall*)(sf::Texture* textureThis);
	using TextureDestructorFn = void(__thiscall*)(sf::Texture* textureThis);
	using LoadTextureFromFileFn = bool(__thiscall*)(sf::Texture* textureThis, std::string* filePath, sf::Rect<int>* size);
	using GetTextureFn = sf::Texture* (__cdecl*)(std::string filePath, bool param_2);
	using LoadSpriteTextureFn = void(__thiscall*)(Sprite* spriteThis);

	ACOLYTE_API extern CopyToImageFn CopyToImage;
	ACOLYTE_API extern LoadImageFromFileFn LoadImageFromFile;
	ACOLYTE_API extern LoadTextureFromImageFn LoadTextureFromImage;
	ACOLYTE_API extern SaveImageToFileFn SaveImageToFile;
	ACOLYTE_API extern TextureConstructorFn TextureConstructor;
	ACOLYTE_API extern TextureDestructorFn TextureDestructor;
	ACOLYTE_API extern LoadTextureFromFileFn LoadTextureFromFile;
	ACOLYTE_API extern GetTextureFn GetTexture;
	ACOLYTE_API extern LoadSpriteTextureFn LoadSpriteTexture;

	ACOLYTE_API extern bool ResourcesInitialized;

	ACOLYTE_API extern sigslot::signal<> OnResourceInitialized;
}
