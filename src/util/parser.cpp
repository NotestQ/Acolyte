#include "Acolyte/logger.h"
#include "parser.h"
#include "toml.hpp"
#include <vector>
#include <string>
#include <filesystem>
#include <sstream>
#include <unordered_set>
#include <algorithm>

static Logger mainLogger("Acolyte");
namespace fs = std::filesystem;

static std::optional<ModManifest> ReadManifest(const fs::path& filePath) {
    try {
        toml::table manifestToml = toml::parse_file(filePath.string());
        ModManifest manifest;

        mainLogger.LogDebug("Reading name");
        std::optional<std::string> name = manifestToml["name"].value<std::string>();
        if (name)
            manifest.name = *name;
        else {
            mainLogger.LogError(filePath.parent_path().filename().string() + "'s manifest has no name! Skipping...");
            return std::nullopt;
        }

        mainLogger.LogDebug("Reading version");
        std::optional<std::string> version = manifestToml["version"].value<std::string>();
        if (version) {
            //TODO: Enforce SemVer
            manifest.version = *version;
        }
        else {
            mainLogger.LogWarning(filePath.parent_path().filename().string() + "'s manifest has no version! Setting to 0.0.0...");
            manifest.version = "0.0.0";
        }

        mainLogger.LogDebug("Reading dependencies");
        if (manifestToml["dependencies"].is_array()) {
            toml::array& dependencyArray = *manifestToml.get_as<toml::array>("dependencies");
            for (auto&& elem : dependencyArray) {
                std::optional<std::string> dependency = elem.value<std::string>();
                if (dependency)
                    manifest.dependencies.insert(*dependency);
            }
        }

        mainLogger.LogDebug("Reading incompatibilities");
        if (manifestToml["incompatible"].is_array()) {
            toml::array& incompatibleArray = *manifestToml.get_as<toml::array>("incompatible");
            for (auto&& elem : incompatibleArray) {
                std::optional<std::string> incompatibility = elem.value<std::string>();
                if (incompatibility)
                    manifest.incompatible.insert(*incompatibility);
            }
        }

        manifest.description = manifestToml["description"].value_or(std::string{});
        manifest.preview = manifestToml["preview"].value_or(std::string("preview.png"));
        manifest.manifest_path = filePath;
        return manifest;
    }
    catch (const toml::parse_error& error) {
        std::stringstream ss;
        ss << "Failed to parse " << filePath << "\n" << error;
        mainLogger.LogError(ss.str());
        return std::nullopt;
    }
}

ModManifest* FindMod(std::vector<ModManifest>& mods, const std::string& name) {
    for (auto& mod : mods) {
        if (mod.name == name) return &mod;
    }
    return nullptr;
}

std::vector<ModManifest> ReadMods(fs::path modsFolderPath) {
    std::vector<ModManifest> mods;
    for (auto& folder : fs::directory_iterator(modsFolderPath)) {
        if (!folder.is_directory()) continue;
        auto path = folder.path() / "manifest.toml";
        if (!fs::is_regular_file(path)) continue;
        auto manifest = ReadManifest(path);
        if (!manifest) continue;
        if (FindMod(mods, manifest->name)) {
            mainLogger.LogError("Duplicate mod name: " + manifest->name);
            continue;
        }
        mods.push_back(*manifest);
    }
    std::sort(mods.begin(), mods.end(), [](auto& first, auto& second) { return first.name < second.name; });
    return mods;
}

bool SortMods(std::vector<ModManifest>& mods, std::string& error) {
    std::vector<ModManifest> sorted;
    std::unordered_set<std::string> remaining;
    for (auto& mod : mods) remaining.insert(mod.name);

    // Pick the first mod that's ready so unrelated mods keep their load order
    while (sorted.size() < mods.size()) {
        auto next = std::find_if(mods.begin(), mods.end(), [&](auto& mod) {
            if (!remaining.contains(mod.name)) return false;
            for (auto& dependency : mod.dependencies) {
                if (remaining.contains(dependency)) return false;
            }
            return true;
        });
        if (next == mods.end()) {
            error = "Circular mod dependencies";
            return false;
        }
        sorted.push_back(*next);
        remaining.erase(next->name);
    }
    mods = std::move(sorted);
    return true;
}

bool CheckModOrder(std::vector<ModManifest>& mods, std::string& error) {
    std::unordered_set<std::string> loaded;
    for (auto& mod : mods) {
        for (auto& dependency : mod.dependencies) {
            if (!loaded.contains(dependency)) {
                error = mod.name + " needs " + dependency + " enabled and loaded before it.";
                return false;
            }
        }
        for (auto& incompatible : mod.incompatible) {
            if (FindMod(mods, incompatible)) {
                error = mod.name + " is incompatible with " + incompatible + ".";
                return false;
            }
        }
        loaded.insert(mod.name);
    }
    return true;
}
