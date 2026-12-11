#pragma once
#include <Acolyte/exports.h>
#include <Acolyte/loadout.h>
#include <Vagante/entities.h>
#include <sigslot/signal.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#undef LoadIcon

namespace sdk::Background {
    using BackgroundList = std::vector<std::pair<BackgroundType, bool>>;
    // Each entry is a background and whether it's unlocked. The last argument is true when the game asks for all backgrounds
    ACOLYTE_API extern sigslot::signal<int, BackgroundList&, bool> OnGetAvailable;

    struct ModdedBackground {
        std::string name;
        int index{};
        int moddedindex{};
        std::string description;
        std::vector<std::string> positive;
        std::vector<std::string> negative;
        bool unlocked = true;

        std::filesystem::path mod_path;
        int iconFrame = 0;
        bool _iconLoaded = false;

        // classIndex is the game's class ID, use ModdedClass::index for custom classes
        // Set shown to false to hide it, or unlocked to false to show it locked
        sigslot::signal<int, bool&, bool&> OnCheckAvailability;

        // Called from PlayerCustomizer::initializePlayer before Player::updateStats
        // Saved stats and items are restored after this when loading a save
        sigslot::signal<::Player&> OnApply;
        sigslot::signal<::Player&, StartingLoadout&> OnStartingLoadout;

        // Call from OnResourceInitialized or UI::OnStep
        ACOLYTE_API ModdedBackground* LoadIcon();
        // You can call this before resources are ready, it queues the icon
        ACOLYTE_API ModdedBackground* LoadAssets();
    };

    // Modded names in registration order
    ACOLYTE_API std::vector<std::string> GetRegisteredNames();

    // Expects: <calling_mod_folder>/backgrounds/<displayName>/icon.png, 24 by 24
    ACOLYTE_API std::optional<ModdedBackground*> Register(std::string displayName, bool loadAssets = true);
    // Uses backgroundName for the folder and displayName for the name shown in game
    ACOLYTE_API std::optional<ModdedBackground*> Register(std::string backgroundName, std::string displayName, bool loadAssets = true);
    // A string literal also converts to bool, keep it on the folder and display name overload
    inline std::optional<ModdedBackground*> Register(std::string backgroundName, const char* displayName, bool loadAssets = true) {
        return Register(backgroundName, std::string(displayName), loadAssets);
    }

    // Expects: <customPath>/icon.png, 24 by 24
    ACOLYTE_API std::optional<ModdedBackground*> RegisterFromPath(std::filesystem::path customPath, std::string displayName, bool loadAssets = true);

    ACOLYTE_API std::optional<ModdedBackground*> GetByName(std::string displayName);
    ACOLYTE_API std::optional<ModdedBackground*> GetByIndex(int gameIndex);
    ACOLYTE_API std::optional<ModdedBackground*> GetByModdedIndex(int moddedIndex);
    ACOLYTE_API bool IsModdedBackground(int gameIndex);
    // Use from UI::OnStep if a condition changed while the menu was open
    ACOLYTE_API void Refresh(PlayerMenu* menu);
}
