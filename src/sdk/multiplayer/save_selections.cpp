#include <save_selections.h>
#include <loader_settings.h>
#include <type_traits>

namespace SaveSelections {
    namespace Extra = sdk::ExtraData::detail;

    struct Definition {
        std::string mod;
        std::string name;
    };
    static std::map<int, Definition> definitions[3];
    static const char* kinds[] = {"class", "background", "affinity"};

    void Register(Kind kind, int id, std::string name) {
        definitions[kind].emplace(id, Definition{Loader::GetCallingModName(), std::move(name)});
    }

    template<class Visit>
    static bool VisitPlayers(GameSave& save, Visit&& visit) {
        for (auto& player : save.m_playerData) {
            if (player.playerClass == NUM_PLAYER_CLASSES) continue;
            if (player.playerClass > NUM_PLAYER_CLASSES && !visit(Class, player.playerClass)) return false;
            if (player.bg >= NUM_BACKGROUNDS && !visit(Background, player.bg)) return false;
            for (auto& affinity : player.affinities) {
                if (affinity.affinityType >= NUM_AFFINITY_TYPES && !visit(Affinity, affinity.affinityType)) return false;
            }
        }
        return true;
    }

    bool IsVanilla(GameSave& save) {
        return VisitPlayers(save, [](Kind, int) { return false; });
    }

    template<class Visit>
    static bool VisitSelections(GameSave& save, std::vector<std::shared_ptr<GameSave>>& groups, Visit visit) {
        if (!VisitPlayers(save, visit)) return false;
        for (auto& group : groups) {
            if (!VisitPlayers(*group, visit)) return false;
        }
        return true;
    }

    static std::string Key(Kind kind, int id) {
        return kinds[kind] + std::to_string(id);
    }

    bool Write(GameSave& save, std::vector<std::shared_ptr<GameSave>>& groups, Extra::Records& records) {
        Extra::Records selections;
        if (!VisitSelections(save, groups, [&](Kind kind, int id) {
            auto found = definitions[kind].find(id);
            if (found == definitions[kind].end()) return false;
            auto& definition = found->second;
            selections.try_emplace(Key(kind, id), Extra::Pack({{"mod", definition.mod}, {"name", definition.name}}));
            return true;
        })) return false;
        if (!selections.empty()) records["selections"] = Extra::Pack(selections);
        return true;
    }

    bool Read(GameSave& save, std::vector<std::shared_ptr<GameSave>>& groups, Extra::Records& records, std::string& error) {
        auto entry = records.find("selections");
        if (entry == records.end()) return true; // Older saves only have Vagante's IDs
        Extra::Records selections;
        if (!Extra::Unpack(entry->second, selections)) return false;
        std::map<int, int> ids[3];
        if (!VisitSelections(save, groups, [&](Kind kind, int oldId) {
            if (ids[kind].contains(oldId)) return true;
            auto found = selections.find(Key(kind, oldId));
            Extra::Records definition;
            if (found == selections.end() || !Extra::Unpack(found->second, definition) ||
                !definition.contains("mod") || !definition.contains("name")) return false;
            auto& mod = definition.at("mod");
            auto& name = definition.at("name");
            for (auto& [id, registered] : definitions[kind]) {
                if (registered.mod == mod && registered.name == name) {
                    ids[kind].emplace(oldId, id);
                    return true;
                }
            }
            error = "Missing " + std::string(kinds[kind]) + " '" + name + "'";
            if (!mod.empty()) error += " from " + mod;
            return false;
        })) return false;

        // Resolve every player first, two mods can trade IDs when their load order changes
        return VisitSelections(save, groups, [&](Kind kind, auto& id) {
            id = static_cast<std::remove_reference_t<decltype(id)>>(ids[kind].at(id));
            return true;
        });
    }
}
