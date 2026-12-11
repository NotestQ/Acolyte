#pragma once
#include <string>
#include <unordered_set>
#include <vector>
#include <optional>
#include <filesystem>

struct ModManifest {
    std::string name;
    std::string version; // TODO: SemVer regex
    std::unordered_set<std::string> dependencies; // TODO: SemVer matching
    std::unordered_set<std::string> incompatible; // TODO: SemVer matching
    std::filesystem::path manifest_path;
    std::string description;
    std::string preview;
};
ModManifest* FindMod(std::vector<ModManifest>& mods, const std::string& name);
std::vector<ModManifest> ReadMods(std::filesystem::path modsFolderPath);
bool SortMods(std::vector<ModManifest>& mods, std::string& error);
bool CheckModOrder(std::vector<ModManifest>& mods, std::string& error);
