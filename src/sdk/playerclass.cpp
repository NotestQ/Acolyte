#include <Acolyte/playerclass.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Acolyte/ui.h>
#include <resource_cache.h>
#include <filesystem>
#include <optional>
#include <algorithm>
#include <safetyhook.hpp>
#include <sdk_registry.h>
#include <save_selections.h>
#undef LoadIcon

namespace fs = std::filesystem;

namespace sdk::PlayerClass {
    static std::unordered_map<std::string, ModdedClass> ModdedClassMap;
    static std::vector<std::string> ModdedClassList;

    std::vector<std::string> GetRegisteredNames() {
        return ModdedClassList;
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

    if (moddedClassAmount < sdk::PlayerClass::ModdedClassList.size()) {
        auto wishSize = vectorSize + sdk::PlayerClass::ModdedClassList.size() - moddedClassAmount;
        playerClassVector.reserve(wishSize); // Reserve so we can push back without the vector resizing every time, micro optimization
        // Keep Random last if it's unlocked
        if (hasRandom)
            playerClassVector.pop_back();

        for (auto i = moddedClassAmount; i < sdk::PlayerClass::ModdedClassList.size(); i++) {
            auto& newClass = sdk::PlayerClass::ModdedClassMap.at(sdk::PlayerClass::ModdedClassList.at(i));
            playerClassVector.push_back(static_cast<PlayerClass>(newClass.index));
        }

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
    static std::vector<ModdedClass*> assetLoadQueue;

    static void LoadQueuedAssets() {
        if (assetLoadQueue.empty() || !sdk::Resources::ResourcesInitialized) return;

        std::vector<ModdedClass*> pending;
        pending.swap(assetLoadQueue);
        for (auto* moddedClass : pending) {
            if (!moddedClass->_textLoaded)
                moddedClass->LoadText();
            if (!moddedClass->_iconLoaded)
                moddedClass->LoadIcon();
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
        assetLoadQueue.push_back(this);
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

    static std::optional<ModdedClass*> RegisterInternal(const fs::path& classPath, const std::string& displayName, bool loadAssets) {
        if (!fs::is_directory(classPath)) {
            playerClassLogger.LogError("Class folder does not exist: " + classPath.string());
            return std::nullopt;
        }

        if (ModdedClassMap.contains(displayName)) {
            playerClassLogger.LogWarning("Class already registered: " + displayName);
            return &ModdedClassMap[displayName];
        }

        auto& newClass = ModdedClassMap[displayName];
        newClass.name = displayName;
        newClass.moddedindex = ModdedClassList.size();
        newClass.index = firstModdedClass + newClass.moddedindex;
        SaveSelections::Register(SaveSelections::Class, newClass.index, displayName);
        newClass.mod_path = classPath;
        newClass.gfxPathStorage = classPath.generic_string() + "/"; // Vagante uses forward slashes so...
        newClass.gfxPath = newClass.gfxPathStorage.c_str(); // Store both as sometimes Vagante needs a pointer with a longer lifetime

        ModdedClassList.push_back(displayName);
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
        // Get calling module path
        auto callingModulePath = Utils::GetCallingModule();
        if (!callingModulePath) {
            playerClassLogger.LogError("Failed to detect calling module for class: " + displayName);
            return std::nullopt;
        }

        // Extract directory from DLL path
        fs::path modFolder = fs::path(*callingModulePath).parent_path();
        fs::path classPath = modFolder / "classes" / className;

        return RegisterInternal(classPath, displayName, loadAssets);
    }

    std::optional<ModdedClass*> RegisterFromPath(const fs::path& customPath, const std::string& displayName, bool loadAssets) {
        return RegisterInternal(customPath, displayName, loadAssets);
    }

    // Older mods import Register with a path under this name
    ACOLYTE_API std::optional<ModdedClass*> Register(const fs::path& customPath, const std::string& displayName, bool loadAssets) {
        return RegisterFromPath(customPath, displayName, loadAssets);
    }

    std::optional<ModdedClass*> GetByName(const std::string& displayName) {
        auto it = ModdedClassMap.find(displayName);
        if (it != ModdedClassMap.end()) {
            return &it->second;
        }
        return std::nullopt;
    }

    std::optional<ModdedClass*> GetByIndex(int gameIndex) {
        if (gameIndex < firstModdedClass) return std::nullopt;
        return GetByModdedIndex(gameIndex - firstModdedClass);
    }

    std::optional<ModdedClass*> GetByModdedIndex(int moddedIndex) {
        if (moddedIndex >= 0 && (uint)moddedIndex < ModdedClassList.size()) {
            return &ModdedClassMap.at(ModdedClassList[moddedIndex]);
        }
        return std::nullopt;
    }

    int GetPlayableClassCount() {
        return 5 + static_cast<int>(ModdedClassList.size());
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

        sdk::Resources::OnResourceInitialized.connect(LoadQueuedAssets);
        sdk::UI::OnStep.connect([](Client*, Input*) { LoadQueuedAssets(); });

        playerClassLogger.LogDebug("PlayerClass system initialized!");
    }
    SDK_REGISTER(InitPlayerClass)
}
