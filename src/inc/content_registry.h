#pragma once
#include <Acolyte/resources.h>
#include <Acolyte/ui.h>
#include <Acolyte/utils.h>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

inline std::optional<std::filesystem::path> GetContentPath(const std::filesystem::path& folder, const std::string& name) {
    auto module = Utils::GetCallingModule();
    if (module) return std::filesystem::path(*module).parent_path() / folder / name;
    static Logger logger("Acolyte");
    logger.LogError("Failed to find the calling mod for " + (folder / name).generic_string());
    return std::nullopt;
}

inline void ConnectAssetLoader(void (*load)()) {
    sdk::Resources::OnResourceInitialized.connect(load);
    sdk::UI::OnStep.connect([load](Client*, Input*) { load(); });
}

template <typename T>
struct ContentRegistry {
    std::deque<T> entries; // Mods keep pointers to these after registering
    std::unordered_map<std::string, int> indices;
    std::vector<T*> assetLoadQueue;

    std::vector<T*> TakeQueuedAssets() {
        std::vector<T*> pending;
        if (sdk::Resources::ResourcesInitialized) pending.swap(assetLoadQueue);
        return pending;
    }

    T& Add(const std::string& name, const std::filesystem::path& path, int firstIndex) {
        int moddedIndex = static_cast<int>(entries.size());
        auto& entry = entries.emplace_back();
        entry.name = name;
        entry.mod_path = path;
        entry.moddedindex = moddedIndex;
        entry.index = firstIndex + moddedIndex;
        indices.emplace(name, moddedIndex);
        return entry;
    }

    std::vector<std::string> Names() {
        std::vector<std::string> names(entries.size());
        for (auto& [name, index] : indices) names[index] = name;
        return names;
    }

    std::optional<T*> Find(const std::string& name) {
        auto found = indices.find(name);
        if (found == indices.end()) return std::nullopt;
        return &entries[found->second];
    }

    std::optional<T*> Find(int moddedIndex) {
        if (moddedIndex < 0 || size_t(moddedIndex) >= entries.size()) return std::nullopt;
        return &entries[moddedIndex];
    }
};
