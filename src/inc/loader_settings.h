#pragma once
#include "parser.h"
#include <cstdint>

struct LoaderSettings {
    std::vector<std::string> disabledMods;
    std::vector<std::string> modOrder;
    std::vector<std::string> packs;
};

namespace Loader {
    extern LoaderSettings settings;
    extern LoaderSettings savedSettings;
    extern std::vector<ModManifest> availableMods;
    extern std::unordered_set<std::string> loadedPacks;
    std::optional<uint64_t> GetGameplayPackHash();
    extern std::string settingsError;
    std::string GetCallingModName();
    void ReadSettings();
    bool SaveSettings(LoaderSettings& value, std::string& error);
    std::vector<ModManifest> GetMods(LoaderSettings& value, bool enabledOnly);
    std::vector<std::string> FindPacks();
    bool Restart(std::string& error);
    void WaitForRestart();
}
