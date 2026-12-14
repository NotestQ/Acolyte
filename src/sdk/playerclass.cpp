#include <Acolyte/playerclass.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Acolyte/ui.h>
#include <resource_cache.h>
#include <content_registry.h>
#include <filesystem>
#include <optional>
#include <algorithm>
#include <safetyhook.hpp>
#include <sdk_registry.h>
#include <save_selections.h>
#undef LoadIcon

namespace fs = std::filesystem;

namespace sdk::PlayerClass {
    static ContentRegistry<ModdedClass> classes;

    std::vector<std::string> GetRegisteredNames() {
        return classes.Names();
    }
}

static Logger playerClassLogger("Acolyte");
static const uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static constexpr int firstModdedClass = NUM_PLAYER_CLASSES + 1; // +1 because 7 is taken
struct ClassMenuSheet {
    std::string path;
    std::unordered_map<int, int> frames;
};
static ClassMenuSheet classIcons{"gui/character_menu/class_icons.png"};
static ClassMenuSheet classText{"gui/character_menu/class_text.png"};
sdk::PlayerClass::GetPlayerClassFn pOriginalGetPlayerClass = nullptr;

void drawCustomizeMenuFrameDetour(SafetyHookContext& ctx) {
    int& frame = *reinterpret_cast<int*>(ctx.esp);
    if (frame < CLASS_RANDOM) return;

    auto menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    auto sprite = reinterpret_cast<Sprite*>(ctx.ecx);
    bool isIcon = sprite == &menu->classIconsSprite;
    auto& sheet = isIcon ? classIcons : classText;
    auto found = sheet.frames.find(frame);
    if (found != sheet.frames.end()) {
        frame = found->second;
        sdk::Resources::RefreshSpriteTexture(*sprite, frame);
        return;
    }

    // A class without its own PNG can still have a frame in the resource pack
    if (!isIcon) frame = frame == CLASS_RANDOM ? 5 : frame - 2;
    auto texture = TextureDataMap.find(sheet.path);
    if (texture != TextureDataMap.end() && texture->second.originalFrames > 0)
        frame = (std::min)(frame, texture->second.originalFrames - 1);
}

void classNameSwitchDetour(SafetyHookContext& ctx) {
    int classIndex = static_cast<int>(ctx.eax);
    auto moddedClass = sdk::PlayerClass::GetByIndex(classIndex);
    if (!moddedClass)
        return;

    std::string* local = reinterpret_cast<std::string*>(ctx.ebp - 0x5c);
    *local = (*moddedClass)->name;

    // Midhooks are trampolines, so they preserve the original instruction
    // We increase the instruction pointer by the amount of bytes in the original instruction to skip it
    ctx.eip = ctx.eip + 5;
}

void classGfxPathDetour(SafetyHookContext& ctx) {
    int classIndex = static_cast<int>(ctx.esi);
    if (!sdk::PlayerClass::IsModdedClass(classIndex))
        return;

    auto moddedClass = sdk::PlayerClass::GetByIndex(classIndex);
    if (!moddedClass) {
        playerClassLogger.LogError("Failed to get class with index " + std::to_string(classIndex));
        return;
    }

    *reinterpret_cast<const char**>(ctx.esp + 4) = (*moddedClass)->gfxPath;
}

void portraitClassSwitchDetour(SafetyHookContext& ctx) {
    // Portraits have a separate class switch, use its first branch and replace the path below
    if (sdk::PlayerClass::GetByIndex(static_cast<int>(ctx.esi)))
        ctx.eip = moduleBaseAddress + 0x2C69EB;
}

void restartPlayerClassDetour(SafetyHookContext& ctx) {
    PlayerClass* classes = reinterpret_cast<PlayerClass*>(ctx.edx);
    if (sdk::PlayerClass::GetByIndex(classes[ctx.esi]))
        ctx.eip += 10; // Skip the comparison with NUM_PLAYER_CLASSES and the jump that clears this slot
}

void checkRestartClassesDetour(SafetyHookContext& ctx) {
    PlayerClass* classes = reinterpret_cast<PlayerClass*>(ctx.edx);
    // Client::newGame falls back to Rogue if it doesn't recognize any of the classes
    if (sdk::PlayerClass::GetByIndex(classes[ctx.eax]))
        ctx.eip = moduleBaseAddress + 0x1506D1;
}

void setStartingItemDetour(SafetyHookContext& ctx) {
    Player* player = reinterpret_cast<Player*>(ctx.ecx);
    auto playerClass = sdk::PlayerClass::GetByIndex(player->playerClass);

    if (!playerClass) {
        playerClassLogger.LogError("Was unexpectedly not able to find index " + std::to_string(player->playerClass));
        return;
    }

    if (!(*playerClass)->_debugUseFallbackWeapon)
        ctx.eip = moduleBaseAddress + 0x30B4E0; // Continue with the background items
}

sdk::PlayerClass::GetClassNameFn pOriginalGetClassName = nullptr;
std::string* __fastcall getClassNameDetour(std::string* returnStoragePtr, int classIndex) {
    auto ret = pOriginalGetClassName(returnStoragePtr, classIndex);
    auto moddedClass = sdk::PlayerClass::GetByIndex(classIndex);
    if (!moddedClass)
        return ret;

    ret->assign((*moddedClass)->name);
    return ret;
}

int __fastcall getPlayerClassDetour(PlayerMenu* menuThis, void*) {
    auto& playerClassVector = menuThis->availableClasses;
    auto vectorSize = playerClassVector.size();
    bool hasRandom = vectorSize > 0 && playerClassVector.back() == CLASS_RANDOM;
    auto classAmount = vectorSize - (hasRandom ? 1 : 0);
    size_t moddedClassAmount = 0;

    if (classAmount > 0) {
        auto lastClass = sdk::PlayerClass::GetByIndex(playerClassVector[classAmount - 1]);
        if (lastClass)
            moddedClassAmount = (*lastClass)->moddedindex + 1;
    }

    auto& classes = sdk::PlayerClass::classes.entries;
    if (moddedClassAmount < classes.size()) {
        auto wishSize = vectorSize + classes.size() - moddedClassAmount;
        playerClassVector.reserve(wishSize); // Reserve so we can push back without the vector resizing every time, micro optimization
        // Keep Random last if it's unlocked
        if (hasRandom)
            playerClassVector.pop_back();

        for (auto i = moddedClassAmount; i < classes.size(); i++)
            playerClassVector.push_back(static_cast<PlayerClass>(classes[i].index));

        if (hasRandom)
            playerClassVector.push_back(CLASS_RANDOM);
    }

    return pOriginalGetPlayerClass(menuThis, NULL);
}

sdk::PlayerClass::SetStartingAttributesFn pOriginalSetStartingAttributes = nullptr;
void __cdecl setStartingAttributesDetour(std::shared_ptr<Player> player, void* unused) {
    Player* playerPtr = player.get();
    auto moddedClass = sdk::PlayerClass::GetByIndex(playerPtr->playerClass);
    if (moddedClass) {
        auto& playerStats = playerPtr->stats;
        const ClassStats& wishStats = (*moddedClass)->stats;

        if (wishStats.STR) playerStats[0] = *wishStats.STR;
        if (wishStats.DEX) playerStats[1] = *wishStats.DEX;
        if (wishStats.VIT) playerStats[2] = *wishStats.VIT;
        if (wishStats.SPD) playerStats[3] = *wishStats.SPD;
        if (wishStats.STA) playerStats[4] = *wishStats.STA;
        if (wishStats.INT) playerStats[5] = *wishStats.INT;
        if (wishStats.LUK) playerStats[6] = *wishStats.LUK;
    };

    pOriginalSetStartingAttributes(player, unused);
}

namespace sdk::PlayerClass {
    static void LoadQueuedAssets() {
        for (auto* moddedClass : classes.TakeQueuedAssets()) {
            moddedClass->LoadText()->LoadIcon();
            if (!moddedClass->_paletteLoaded)
                moddedClass->LoadPalettes();
        }
    }

    ModdedClass* ModdedClass::LoadPalettes() {
        if (!sdk::Resources::ResourcesInitialized) return this;
        bool loaded = true;
        for (int paletteI = 1; paletteI <= 4; paletteI++) {
            fs::path palettePath = mod_path / std::to_string(paletteI);
            if (!fs::is_directory(palettePath)) {
                playerClassLogger.LogWarning("Palette folder with index " + std::to_string(paletteI) + " not found! Skipping...");
                continue;
            }

            for (auto& entry : fs::directory_iterator(palettePath)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".png") continue;
                auto path = entry.path().generic_string();
                if (!sdk::Resources::LoadPaletteTexture(path)) {
                    playerClassLogger.LogError("Failed to load palette texture: " + path);
                    loaded = false;
                }
            }
        }
        _paletteLoaded = loaded;
        return this;
    }

    static bool LoadClassFrame(ClassMenuSheet& sheet, int index, fs::path imagePath) {
        int frame = sdk::Resources::AppendTextureFrame(sheet.path, imagePath.string(), 64);
        if (frame < 0) return false;
        sheet.frames[index] = frame;
        return true;
    }

    ModdedClass* ModdedClass::LoadIcon() {
        if (_iconLoaded) return this;
        auto path = mod_path / "icon.png";
        if (fs::is_regular_file(path))
            _iconLoaded = LoadClassFrame(classIcons, index, path);
        return this;
    }

    ModdedClass* ModdedClass::LoadText() {
        if (!_textLoaded)
            _textLoaded = LoadClassFrame(classText, index, mod_path / "text.png");
        return this;
    }

    ModdedClass* ModdedClass::LoadAssets() {
        classes.assetLoadQueue.push_back(this);
        return this;
    }  
   
    ModdedClass* ModdedClass::SetStats(const ClassStats& stats) {
        if (stats.STR) this->stats.STR = *stats.STR;
        if (stats.DEX) this->stats.DEX = *stats.DEX;
        if (stats.VIT) this->stats.VIT = *stats.VIT;
        if (stats.SPD) this->stats.SPD = *stats.SPD;
        if (stats.STA) this->stats.STA = *stats.STA;
        if (stats.INT) this->stats.INT = *stats.INT;
        if (stats.LUK) this->stats.LUK = *stats.LUK;
        return this;
    }

    std::optional<ModdedClass*> RegisterFromPath(const fs::path& classPath, const std::string& displayName, bool loadAssets) {
        if (!fs::is_directory(classPath)) {
            playerClassLogger.LogError("Class folder does not exist: " + classPath.string());
            return std::nullopt;
        }

        if (auto existing = classes.Find(displayName)) {
            playerClassLogger.LogWarning("Class already registered: " + displayName);
            return existing;
        }

        auto& newClass = classes.Add(displayName, classPath, firstModdedClass);
        SaveSelections::Register(SaveSelections::Class, newClass.index, displayName);
        newClass.gfxPathStorage = classPath.generic_string() + "/"; // Vagante uses forward slashes so...
        newClass.gfxPath = newClass.gfxPathStorage.c_str(); // Store both as sometimes Vagante needs a pointer with a longer lifetime

        playerClassLogger.LogDebug("Registered class '" + displayName + "' at modded index " +
            std::to_string(newClass.moddedindex) + " and game index " +
            std::to_string(newClass.index));

        if (loadAssets)
            newClass.LoadAssets();

        return &newClass;
    }

    std::optional<ModdedClass*> Register(const std::string& displayName, bool loadAssets) {
        return Register(displayName, displayName, loadAssets);
    }

    std::optional<ModdedClass*> Register(const std::string& className, const std::string& displayName, bool loadAssets) {
        auto path = GetContentPath("classes", className);
        if (!path) return std::nullopt;
        return RegisterFromPath(*path, displayName, loadAssets);
    }

    // Older mods import Register with a path under this name
    ACOLYTE_API std::optional<ModdedClass*> Register(const fs::path& customPath, const std::string& displayName, bool loadAssets) {
        return RegisterFromPath(customPath, displayName, loadAssets);
    }

    std::optional<ModdedClass*> GetByName(const std::string& displayName) {
        return classes.Find(displayName);
    }

    std::optional<ModdedClass*> GetByIndex(int gameIndex) {
        if (gameIndex < firstModdedClass) return std::nullopt;
        return GetByModdedIndex(gameIndex - firstModdedClass);
    }

    std::optional<ModdedClass*> GetByModdedIndex(int moddedIndex) {
        return classes.Find(moddedIndex);
    }

    int GetPlayableClassCount() {
        return 5 + static_cast<int>(classes.entries.size());
    }

    bool IsModdedClass(int gameIndex) {
        return gameIndex >= firstModdedClass;
    }

    void InitPlayerClass() {
        playerClassLogger.LogDebug("Initializing PlayerClass system...");
        Utils::CreateHook(reinterpret_cast<void**>(reinterpret_cast<GetPlayerClassFn>(moduleBaseAddress + 0x31E430)), &getPlayerClassDetour, reinterpret_cast<void**>(&pOriginalGetPlayerClass));
        Utils::CreateHook(reinterpret_cast<void**>(reinterpret_cast<GetClassNameFn>(moduleBaseAddress + 0x2C7EE0)), &getClassNameDetour, reinterpret_cast<void**>(&pOriginalGetClassName));
        Utils::CreateHook(reinterpret_cast<void**>(reinterpret_cast<SetStartingAttributesFn>(moduleBaseAddress + 0x30C7D0)), &setStartingAttributesDetour, reinterpret_cast<void**>(&pOriginalSetStartingAttributes));
        
        static SafetyHookMid clasGfxPathSwitchHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x2C7FF7), classGfxPathDetour); // Line 46? of drawGameOverStats
        static SafetyHookMid portraitClassSwitchHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x2C69DB), portraitClassSwitchDetour);
        static SafetyHookMid portraitGfxPathHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x2C69F7), classGfxPathDetour);
        static SafetyHookMid classNameSwitchHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x318094), classNameSwitchDetour); // Line 389 of drawGameOverStats
        static SafetyHookMid classIconFrameHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x313152), drawCustomizeMenuFrameDetour);
        static SafetyHookMid classTextFrameHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x31316C), drawCustomizeMenuFrameDetour);
        static SafetyHookMid setStartingItemHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x30C56E), setStartingItemDetour); // Line 859 of setStartingItems

        static SafetyHookMid restartClassHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C1B0D), restartPlayerClassDetour);
        static SafetyHookMid checkRestartClassesHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1506C1), checkRestartClassesDetour);

        ConnectAssetLoader(LoadQueuedAssets);

        playerClassLogger.LogDebug("PlayerClass system initialized!");
    }
    SDK_REGISTER(InitPlayerClass)
}
