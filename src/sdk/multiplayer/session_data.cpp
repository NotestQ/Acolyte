#include <session_data.h>
#include <mod_net.h>
#include <Acolyte/settings.h>
#include <Acolyte/ui.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Vagante/client.h>
#include <extra_storage.h>
#include "multiplayer.h"
#include <array>
#include <mutex>

namespace Extra = sdk::ExtraData::detail;
using sdk::Settings::HostSetting;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static Logger sessionLogger("Acolyte");

struct SettingValues : HostSetting {
    std::string local;
    std::optional<std::string> remote;
};
static std::map<std::string, SettingValues> settings;
static std::mutex settingsMutex;

HostSetting* sdk::Settings::RegisterHostSetting(std::string name, std::string localValue) {
    if (name.empty()) return nullptr;
    std::lock_guard lock(settingsMutex);
    auto [it, added] = settings.try_emplace(std::move(name));
    if (!added) return nullptr;
    it->second.local = std::move(localValue);
    return &it->second;
}

std::string HostSetting::Get() {
    auto& setting = *static_cast<SettingValues*>(this);
    std::lock_guard lock(settingsMutex);
    return setting.remote.value_or(setting.local);
}

void HostSetting::Set(std::string value) {
    auto& setting = *static_cast<SettingValues*>(this);
    {
        std::lock_guard lock(settingsMutex);
        if (setting.local == value) return;
        setting.local = value;
        if (setting.remote) return;
    }
    OnChange(value);
}

static void ApplyHostSettings(const Extra::Records& values) {
    std::vector<std::pair<HostSetting*, std::string>> changed;
    {
        std::lock_guard lock(settingsMutex);
        for (auto& [name, setting] : settings) {
            auto found = values.find(name);
            auto previous = setting.remote.value_or(setting.local);
            if (found == values.end()) setting.remote.reset();
            else setting.remote = found->second;
            auto value = setting.remote.value_or(setting.local);
            if (value != previous) changed.emplace_back(&setting, std::move(value));
        }
    }
    for (auto& [setting, value] : changed) setting->OnChange(value);
}

static std::string EntityKey(int id, Entity& entity) {
    return "e" + std::to_string(id) + "." + std::to_string(int(entity.type));
}

static std::string Capture(Server& server) {
    Extra::Records records, values;
    {
        std::lock_guard lock(settingsMutex);
        for (auto& [name, setting] : settings) values[name] = setting.local;
    }
    if (!values.empty()) records["settings"] = Extra::Pack(values);
    if (Extra::HasReplicatedData()) {
        for (auto& [id, entity] : server.netEntities) {
            if (!entity || entity->type == TYPE_PLAYER) continue;
            auto bytes = Extra::Write(entity, true);
            if (!bytes.empty()) records[EntityKey(id, *entity)] = Extra::Pack(bytes);
        }
        for (auto& player : server.gameEngine.players) {
            if (!player) continue;
            auto bytes = Extra::WritePlayer(*player, true);
            if (!bytes.empty()) records[EntityKey(player->netId, *player)] = std::move(bytes);
        }
    }
    return Extra::Pack(records);
}

static constexpr uint sessionTag = 0x33444341; // ACD3
static constexpr uint chunkSize = 768;
static constexpr int headerBits = 5 * 32;
static constexpr uint maxTransfer = 4 * 1024 * 1024;
struct OutgoingData {
    std::shared_ptr<std::string> bytes;
    uint offset = 0;
    uint sequence = 0;
    std::shared_ptr<std::string> lastSent;
    ulong64 retryAt = 0;
};
static std::array<OutgoingData, Multiplayer::playerSlots> outgoing;
static std::shared_ptr<std::string> latest;
static ulong64 capturedAt;
static Level* lastLevel;
static uint sequence;

static void UpdateSessionData(Server& server, ulong64 now) {
    if (latest && lastLevel == server.gameEngine.currLevel && now - capturedAt < 500) return;
    if (lastLevel != server.gameEngine.currLevel) outgoing = {};
    lastLevel = server.gameEngine.currLevel;
    capturedAt = now;
    auto data = Capture(server);
    if (data.size() > maxTransfer) {
        sessionLogger.LogError("Replicated mod data exceeds 4 MiB");
        data.clear();
    }
    if (!latest || *latest != data) latest = std::make_shared<std::string>(std::move(data));
}

static void writeSessionDataDetour(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaHost) return;
    auto& server = *reinterpret_cast<Server*>(ctx.edi);
    auto& message = *reinterpret_cast<Message*>(ctx.ebx);
    auto slot = *reinterpret_cast<uchar*>(ctx.ebp + 8);
    if (slot >= outgoing.size() || message.overflowed) return;
    ModNet::WriteState(server, slot, **reinterpret_cast<Snapshot**>(ctx.ebp - 0x6C), message);
    auto now = GetTickCount64();
    UpdateSessionData(server, now);
    auto& send = outgoing[slot];
    if (!send.bytes) {
        if (latest->empty() || (send.lastSent == latest && now < send.retryAt)) return;
        send.bytes = latest;
        send.offset = 0;
        // Keep the sequence when resending so the client can fill in chunks it missed
        if (send.lastSent != latest) send.sequence = ++sequence;
    }
    // Leave the native snapshot intact if it already fills this message
    int room = (message.maxBit - message.bit) / 8 - headerBits / 8 - 1;
    if (room <= 0) return;
    uint count = (std::min)({uint(room), chunkSize, uint(send.bytes->size()) - send.offset});
    for (uint value : {sessionTag, send.sequence, uint(send.bytes->size()), send.offset, count})
        Multiplayer::WriteBits(&message, value, 32, true);
    for (uint i = 0; i < count; ++i)
        Multiplayer::WriteBits(&message, uchar((*send.bytes)[send.offset + i]), 8, true);
    send.offset += count;
    if (send.offset == send.bytes->size()) {
        send.lastSent = std::move(send.bytes);
        send.retryAt = now + 2000;
    }
}

static Client* receivingClient;
static uint receivingSequence;
static std::string received;
static std::vector<bool> receivedBytes;
static uint receivedCount;

static void ResetSessionData(Client* client) {
    if (!receivingClient || (client && client != receivingClient)) return;
    receivingClient = nullptr;
    received.clear();
    receivedBytes.clear();
    receivedCount = 0;
    ApplyHostSettings({});
}

static void ApplySessionData(Client& client) {
    Extra::Records records, values;
    if (!Extra::Unpack(received, records)) return;
    auto settingsRecord = records.find("settings");
    if (settingsRecord != records.end() && !Extra::Unpack(settingsRecord->second, values)) return;
    ApplyHostSettings(values);
    for (auto& [netId, entity] : client.netEntities) {
        if (!entity) continue;
        auto found = records.find(EntityKey(netId, *entity));
        if (found == records.end()) continue;
        if (entity->type == TYPE_PLAYER)
            Extra::ReadPlayer(*static_cast<Player*>(entity.get()), found->second, true);
        else if (Extra::Unpack(found->second, values)) Extra::Read(entity, values, true);
    }
}

void ReadSessionData(Client& client, Message& message) {
    if (Multiplayer::vanillaClient || !message.buffer || message.bit < 0) return;
    ModNet::ReadState(client, message);
    if (client.server) return;
    auto messageBits = uint64_t(message.bufferSize) * 8;
    if (messageBits < uint64_t(message.bit) + headerBits) return;
    int bit = message.bit;
    int uncompressed = message.uncompressBit;
    if (uint(Multiplayer::ReadBits(&message, 32, true)) != sessionTag) {
        message.bit = bit;
        message.uncompressBit = uncompressed;
        return;
    }
    uint id = Multiplayer::ReadBits(&message, 32, true);
    uint size = Multiplayer::ReadBits(&message, 32, true);
    uint offset = Multiplayer::ReadBits(&message, 32, true);
    uint count = Multiplayer::ReadBits(&message, 32, true);
    if (size > maxTransfer || !count || count > chunkSize || offset > size || count > size - offset ||
        messageBits < uint64_t(message.bit) + count * 8) return;
    if (receivingClient != &client) ResetSessionData(nullptr);
    if (receivingClient && int32_t(id - receivingSequence) < 0) return;
    if (!receivingClient || id != receivingSequence || (!offset && receivedCount == size)) {
        receivingClient = &client;
        receivingSequence = id;
        received.resize(size);
        receivedBytes.assign(size, false);
        receivedCount = 0;
    }
    if (received.size() != size || receivedCount == size) return;
    for (uint i = offset; i < offset + count; ++i) {
        received[i] = char(Multiplayer::ReadBits(&message, 8, true));
        if (!receivedBytes[i]) {
            receivedBytes[i] = true;
            ++receivedCount;
        }
    }
    if (receivedCount == size) ApplySessionData(client);
}

static void sessionStep(Client* client, Input*) {
    if (receivingClient == client && client->netState != CLIENT_CONNECTED_AUTHENTICATED) ResetSessionData(client);
}

void Multiplayer::InitSessionData() {
    ModNet::Init();
    static SafetyHookMid sessionDataHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3668DB), writeSessionDataDetour);
    sdk::UI::OnStep.connect(sessionStep);
    sdk::UI::OnClientDestroyed.connect(ResetSessionData);
}
