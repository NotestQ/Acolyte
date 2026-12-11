#include <extra_storage.h>
#include <Vagante/items.h>
#include <cstring>
#include <set>

namespace sdk::ExtraData::detail {
    std::string Pack(const Records& records) {
        std::string bytes;
        auto append = [&](const std::string& value) {
            uint size = static_cast<uint>(value.size());
            bytes.append(reinterpret_cast<char*>(&size), sizeof(size));
            bytes.append(value);
        };
        for (auto& [key, value] : records) {
            append(key);
            append(value);
        }
        return bytes;
    }

    bool Unpack(std::string_view bytes, Records& records) {
        Records result;
        auto read = [&](std::string_view& value) {
            if (bytes.size() < sizeof(uint)) return false;
            uint size;
            std::memcpy(&size, bytes.data(), sizeof(size));
            bytes.remove_prefix(sizeof(size));
            if (size > bytes.size()) return false;
            value = bytes.substr(0, size);
            bytes.remove_prefix(size);
            return true;
        };
        while (!bytes.empty()) {
            std::string_view key, value;
            if (!read(key) || key.empty() || !read(value)) return false;
            if (!result.emplace(key, value).second) return false;
        }
        records.swap(result);
        return true;
    }

    template<class Visit>
    static void VisitItem(std::shared_ptr<::Item> item, std::string path, bool network, std::set<::Item*>& visited, Visit& visit) {
        if (!item || !visited.insert(item.get()).second) return;
        if (network && item->netId >= 0) path = "id" + std::to_string(item->netId);
        path += "." + std::to_string(item->itemType);
        visit(path, item);
        for (size_t i = 0; i < item->storedItems.size(); i++)
            VisitItem(item->storedItems[i].lock(), path + "/" + std::to_string(i), network, visited, visit);
    }

    template<class Visit>
    static void VisitPlayer(::Player& player, bool network, Visit visit) {
        visit("player", GetLifetime(&player));
        visit("inventory", GetLifetime(&player.inventory));

        std::set<::Item*> visited;
        for (int x = 0; player.inventory.items && x < 7; x++) {
            for (int y = 0; y < 5; y++)
                VisitItem(player.inventory.items[x][y], std::to_string(x * 5 + y), network, visited, visit);
        }
        if (!network) {
            for (size_t i = 0; i < player.inventory.equipment.size(); ++i)
                VisitItem(player.inventory.equipment[i], "equipment" + std::to_string(i), false, visited, visit);
            VisitItem(player.inventory.currMeleeItem, "melee", false, visited, visit);
            VisitItem(player.inventory.currRangeItem, "ranged", false, visited, visit);
            VisitItem(player.inventory.unarmedItem, "unarmed", false, visited, visit);
        }
    }

    std::string WritePlayer(::Player& player, bool network) {
        Records entries;
        VisitPlayer(player, network, [&](std::string path, std::shared_ptr<void> owner) {
            auto records = Write(owner, network);
            if (!records.empty()) entries.emplace(std::move(path), Pack(records));
        });
        return Pack(entries);
    }

    void ReadPlayer(::Player& player, std::string_view bytes, bool network) {
        Records entries;
        if (bytes.empty() || !Unpack(bytes, entries)) return;
        VisitPlayer(player, network, [&](std::string path, std::shared_ptr<void> owner) {
            auto found = entries.find(path);
            Records records;
            if (found != entries.end() && Unpack(found->second, records)) Read(owner, records, network, path == "inventory");
        });
    }

    std::string WriteSavedPlayer(::Player& player, const SavedPlayers& players) {
        Records entries;
        VisitPlayer(player, false, [&](std::string path, std::shared_ptr<void> owner) {
            auto plain = Write(owner, false);
            if (!plain.empty()) entries.emplace(path, Pack(plain));
            auto scoped = WriteScopes(owner, players);
            if (!scoped.empty()) entries.emplace("scopes/" + path, Pack(scoped));
        });
        return Pack(entries);
    }

    void ReadSavedPlayer(::Player& player, std::string_view bytes, const SavedPlayers& players) {
        Records entries;
        if (!Unpack(bytes, entries)) return;
        VisitPlayer(player, false, [&](std::string path, std::shared_ptr<void> owner) {
            Records fields;
            auto plain = entries.find(path);
            if (plain != entries.end() && Unpack(plain->second, fields)) Read(owner, fields, false, path == "inventory");
            auto scoped = entries.find("scopes/" + path);
            if (scoped != entries.end() && Unpack(scoped->second, fields)) ReadScopes(owner, path == "inventory", fields, players);
        });
    }
}
