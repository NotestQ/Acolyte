#include <extra_storage.h>
#include <Vagante/items.h>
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
        while (!bytes.empty()) {
            std::string_view key, value;
            if (!Blob(bytes, key) || key.empty() || !Blob(bytes, value)) return false;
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
        VisitInventoryItems(player.inventory, !network, [&](const auto& item, const char* slot, int index) {
            if (!item) return;
            std::string path = slot;
            if (index >= 0) path += std::to_string(index);
            VisitItem(item, std::move(path), network, visited, visit);
        });
    }

    std::string WritePlayer(::Player& player, const SavedPlayers* savedPlayers) {
        bool network = !savedPlayers;
        Records entries;
        VisitPlayer(player, network, [&](std::string path, std::shared_ptr<void> owner) {
            auto plain = Write(owner, network);
            if (!plain.empty()) entries.emplace(path, Pack(plain));
            if (!savedPlayers) return;
            auto scoped = WriteScopes(owner, *savedPlayers);
            if (!scoped.empty()) entries.emplace("scopes/" + path, Pack(scoped));
        });
        return Pack(entries);
    }

    void ReadPlayer(::Player& player, std::string_view bytes, const SavedPlayers* savedPlayers) {
        Records entries;
        if (bytes.empty() || !Unpack(bytes, entries)) return;
        bool network = !savedPlayers;
        VisitPlayer(player, network, [&](std::string path, std::shared_ptr<void> owner) {
            Records fields;
            auto plain = entries.find(path);
            if (plain != entries.end() && Unpack(plain->second, fields)) Read(owner, fields, network, path == "inventory");
            if (!savedPlayers) return;
            auto scoped = entries.find("scopes/" + path);
            if (scoped != entries.end() && Unpack(scoped->second, fields)) ReadScopes(owner, path == "inventory", fields, *savedPlayers);
        });
    }
}
