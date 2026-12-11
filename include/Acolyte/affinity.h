#pragma once
#include <Acolyte/exports.h>
#include <Vagante/entities.h>
#include <sigslot/signal.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#undef LoadIcon

namespace sdk::Affinity {
    struct AffinitySkill {
        std::string name;
        std::string description;
        // Runs when this level is reached, also called when loading saves or reconnecting
        sigslot::signal<::Player&> OnApply;
    };

    struct ModdedAffinity {
        std::string name;
        int index{};
        int moddedindex{};
        // One entry per level, fill these before starting a run
        std::vector<AffinitySkill> skills;
        bool availableToRandom = true;

        std::filesystem::path mod_path;
        int iconFrame = 0;
        bool _iconLoaded = false;

        // Call from OnResourceInitialized or UI::OnStep
        ACOLYTE_API ModdedAffinity* LoadIcon();
        // You can call this before resources are ready, it queues the icon
        ACOLYTE_API ModdedAffinity* LoadAssets();
    };

    // Modded names in registration order
    ACOLYTE_API std::vector<std::string> GetRegisteredNames();

    // Expects: <calling_mod_folder>/affinities/<displayName>/icon.png, 14 by 14
    ACOLYTE_API std::optional<ModdedAffinity*> Register(std::string displayName, uint levels = 4, bool loadAssets = true);
    // Uses affinityName for the folder and displayName for the name shown in game
    ACOLYTE_API std::optional<ModdedAffinity*> Register(std::string affinityName, std::string displayName, uint levels = 4, bool loadAssets = true);
    // Expects: <customPath>/icon.png, 14 by 14
    ACOLYTE_API std::optional<ModdedAffinity*> RegisterFromPath(std::filesystem::path customPath, std::string displayName, uint levels = 4, bool loadAssets = true);

    ACOLYTE_API std::optional<ModdedAffinity*> GetByName(std::string displayName);
    ACOLYTE_API std::optional<ModdedAffinity*> GetByIndex(int gameIndex);
    ACOLYTE_API std::optional<ModdedAffinity*> GetByModdedIndex(int moddedIndex);
    ACOLYTE_API bool IsModdedAffinity(int gameIndex);

    // Replaces the class trees for vanilla or custom classes, keeps the stat trees
    // Applies to new players, saved and randomized affinities keep their own lists
    ACOLYTE_API bool SetClassAffinities(int classIndex, std::vector<AffinityType> affinities);
    // Choose which of STR, DEX, VIT, INT and LUK have trees. Pass {} for none
    ACOLYTE_API bool SetClassStatTrees(int classIndex, std::vector<PlayerStat> stats);
    ACOLYTE_API ::Affinity* Find(::Player* player, int affinityType);
}
