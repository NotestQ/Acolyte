#pragma once
#include "Vagante/entities.h"
#include <Vagante/ui.h>
#include <Acolyte/exports.h>
#include <Acolyte/loadout.h>
#include <string>
#include <optional>
#include <filesystem>
#include <vector>
#include <unordered_map>
#undef LoadIcon

struct ClassStats {
    std::optional<int> STR;
    std::optional<int> DEX;
    std::optional<int> VIT;
    std::optional<int> SPD;
    std::optional<int> STA;
    std::optional<int> INT;
    std::optional<int> LUK;
};

static std::vector<std::string> PlayerClassList{ // Full base class list without enum trickery, index -> string
    "CLASS_KNIGHT",
    "CLASS_ROGUE",
    "CLASS_MAGE",
    "CLASS_DEPRIVED",
    "CLASS_BEASTMASTER",
    "CLASS_SKELETON",
    "CLASS_RANDOM",
};
static std::unordered_map<std::string, int> ClassNameToIndex{ // string -> index helper
    {"CLASS_KNIGHT", 0},
    {"CLASS_ROGUE", 1},
    {"CLASS_MAGE", 2},
    {"CLASS_DEPRIVED", 3},
    {"CLASS_BEASTMASTER", 4},
    {"CLASS_SKELETON", 5},
    {"CLASS_RANDOM", 6},
};

namespace sdk::PlayerClass {
    struct ModdedClass {
        std::string name;
        int index{};
        int moddedindex{};
        ClassStats stats{};

        // I dislike the concept of private variables in a modding environment
        // My mind can and may be changed
        std::filesystem::path mod_path;
        std::string gfxPathStorage;
        const char* gfxPath{};
        bool _debugUseFallbackWeapon = false;
        bool _paletteLoaded = false;
        bool _textLoaded = false;
        bool _iconLoaded = false;

        // Call from OnResourceInitialized or UI::OnStep
        ACOLYTE_API ModdedClass* LoadPalettes();
        ACOLYTE_API ModdedClass* LoadText();
        ACOLYTE_API ModdedClass* LoadIcon();
        // You can call this before resources are ready, it queues the text, icon and palettes
        ACOLYTE_API ModdedClass* LoadAssets();

        // Helper to set multiple stats at once and be able to chain call functions
        ACOLYTE_API ModdedClass* SetStats(const ClassStats& stats);
        // Returns nullptr if an item came from StartingItem::From, give those in OnStartingLoadout instead
        ACOLYTE_API ModdedClass* SetLoadout(StartingLoadout loadout);
    };

    using GetClassNameFn = std::string* (__fastcall*)(std::string* __return_storage_ptr__, int classIndex);
    using GetPlayerClassFn = int(__fastcall*)(PlayerMenu* menuThis, void* edx);
    using SetStartingAttributesFn = void(__cdecl*)(std::shared_ptr<::Player> player, void* unused);

    // Modded names in registration order
    ACOLYTE_API std::vector<std::string> GetRegisteredNames();

    // New player class using displayName for both folder and display
    // Expects: <calling_mod_folder>/classes/<displayName>/text.png, optional icon.png and /1 - 4
    ACOLYTE_API std::optional<ModdedClass*> Register(const std::string& displayName, bool loadAssets = true);

    // New player class with separate folder name and display name
    // Expects: <calling_mod_folder>/classes/<className>/text.png, optional icon.png and /1 - 4
    ACOLYTE_API std::optional<ModdedClass*> Register(const std::string& className, const std::string& displayName, bool loadAssets = true);
    // A string literal also converts to bool, keep it on the folder and display name overload
    inline std::optional<ModdedClass*> Register(const std::string& className, const char* displayName, bool loadAssets = true) {
        return Register(className, std::string(displayName), loadAssets);
    }

    // New player class with custom path
    // Expects: <customPath>/text.png, optional icon.png and /1 - 4
    ACOLYTE_API std::optional<ModdedClass*> RegisterFromPath(const std::filesystem::path& customPath, const std::string& displayName, bool loadAssets = true);

    // Helper functions

    ACOLYTE_API int GetPlayableClassCount();

    ACOLYTE_API std::optional<ModdedClass*> GetByName(const std::string& displayName);
    ACOLYTE_API std::optional<ModdedClass*> GetByIndex(int gameIndex);
    ACOLYTE_API std::optional<ModdedClass*> GetByModdedIndex(int moddedIndex);
    ACOLYTE_API bool IsModdedClass(int gameIndex);
}
