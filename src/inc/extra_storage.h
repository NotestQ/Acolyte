#pragma once
#include <Acolyte/extradata.h>
#include <map>

namespace sdk::ExtraData::detail {
    struct SharedRecord {
        std::shared_ptr<void> owner;
        bool inventory;
        std::shared_ptr<::Player> player;
        std::string name;
        std::shared_ptr<void> data;
        Codec codec;
    };
    // The transport only keeps the bytes captured at Attach or SyncToServer
    bool SubmitRecord(const SharedRecord& record, bool create);
    std::shared_ptr<void> ApplyRecord(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
        std::string name, std::string_view bytes, bool create);
    using Records = std::map<std::string, std::string>;
    Records Write(std::shared_ptr<void> owner, bool network);
    void Read(std::shared_ptr<void> owner, const Records& records, bool network, bool inventory = false);
    std::string Pack(const Records& records);
    bool Unpack(std::string_view bytes, Records& records);
    std::string WritePlayer(::Player& player, bool network);
    void ReadPlayer(::Player& player, std::string_view bytes, bool network);
    using SavedPlayers = std::vector<std::shared_ptr<::Player>>;
    Records WriteScopes(std::shared_ptr<void> owner, const SavedPlayers& players);
    void ReadScopes(std::shared_ptr<void> owner, bool inventory, const Records& records, const SavedPlayers& players);
    std::string WriteSavedPlayer(::Player& player, const SavedPlayers& players);
    void ReadSavedPlayer(::Player& player, std::string_view bytes, const SavedPlayers& players);
    bool HasReplicatedData();
    bool CacheHandle(const std::shared_ptr<void>& handle);
    bool CanDeliver(const std::shared_ptr<void>& owner, void* data);
}
