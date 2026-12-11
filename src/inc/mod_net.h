#pragma once
#include <Vagante/client.h>
#include <Acolyte/extradata.h>
#include <windows.h>
#include <string_view>

namespace sdk::ExtraData::detail { struct SharedRecord; }

namespace ModNet {
    std::shared_ptr<void> Access(const sdk::ExtraData::detail::SharedRecord& record, bool attach,
        sdk::ExtraData::detail::ReadyCallback callback);
    void WhenLocal(const std::shared_ptr<void>& owner, const std::shared_ptr<Player>& player,
        std::shared_ptr<void> data, sdk::ExtraData::detail::ReadyCallback callback);
    void CancelAttachments();
    bool Publish(const sdk::ExtraData::detail::SharedRecord& record, const std::shared_ptr<void>& handle);
    void Init();
    void RegisterModule(HMODULE module, std::string name, void(__cdecl* load)());
    void WriteState(Server& server, unsigned slot, Snapshot& snapshot, Message& message);
    void ReadState(Client& client, Message& message);
    void BeginRun(GameEngine& game);
    void Enable();
}
