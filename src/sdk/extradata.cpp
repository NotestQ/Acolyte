#include <Acolyte/extradata.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <sdk_registry.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <utility>
#include <set>
#include <charconv>
#include <extra_storage.h>
#include <mod_net.h>
#include <Vagante/items.h>

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static Logger extraDataLogger("Acolyte");
namespace Extra = sdk::ExtraData::detail;

struct DataKey {
    std::string type;
    std::weak_ptr<::Player> player;
    bool local = false;
    bool operator<(const DataKey& other) const {
        if (type != other.type) return type < other.type;
        if (local != other.local) return local < other.local;
        return player.owner_before(other.player);
    }
    bool HasPlayer() const { return player.owner_before(std::weak_ptr<::Player>{}) || std::weak_ptr<::Player>{}.owner_before(player); }
};

struct ObjectData {
    std::weak_ptr<void> lifetime;
    bool inventory = false;
    std::map<DataKey, std::shared_ptr<void>> extras;
    std::map<std::string, std::string> received;
};

static std::mutex dataMutex;
static std::map<void*, ObjectData> objects;
static std::map<void*, void*> extraOwners;
static std::map<std::pair<void*, DataKey>, DWORD> creating;
static std::condition_variable dataReady;
static bool shuttingDown;
static std::map<std::string, Extra::Codec> codecs;
static std::map<std::string, void(*)(void*, void*)> sharedTypes;
using CopyItem = std::shared_ptr<Item>*(__fastcall*)(std::shared_ptr<Item>*, Item*);
static CopyItem copyItem;

static std::shared_ptr<Item>* __fastcall copyItemDetour(std::shared_ptr<Item>* out, Item* original) {
    copyItem(out, original);
    Extra::CopyData(Extra::GetLifetime(original), *out, {});
    return out;
}

static void LinkExtra(std::shared_ptr<void>& owner, const DataKey& type, std::shared_ptr<void>& data, bool inventory) {
    auto& object = objects[owner.get()];
    object.lifetime = owner;
    object.inventory |= inventory;
    auto extra = object.extras.emplace(type, data).first;
    try {
        extraOwners.emplace(data.get(), owner.get());
    } catch (...) {
        object.extras.erase(extra);
        throw;
    }
}

static auto UnlinkExtras(decltype(objects)::iterator found) {
    for (auto& [type, extra] : found->second.extras)
        extraOwners.erase(extra.get());
    return objects.extract(found);
}

static void removeData(void* owner) {
    // An extra's destructor can call Find, release the lock before destroying it
    decltype(objects)::node_type oldData;
    std::lock_guard lock(dataMutex);
    auto found = objects.find(owner);
    if (found != objects.end())
        oldData = UnlinkExtras(found);
}

static void entityDestroyDetour(SafetyHookContext& ctx) {
    removeData(reinterpret_cast<Entity*>(ctx.ecx));
}

static void inventoryDestroyDetour(SafetyHookContext& ctx) {
    removeData(reinterpret_cast<Inventory*>(ctx.ecx));
}

static void clearData() {
    {
        std::lock_guard lock(dataMutex);
        if (shuttingDown) return;
        shuttingDown = true;
    }
    dataReady.notify_all();
    ModNet::CancelAttachments();
    sdk::ExtraData::OnShutdown();
    sdk::ExtraData::OnShutdown.disconnect_all();

    std::map<void*, ObjectData> oldObjects;
    decltype(codecs) oldCodecs;
    std::lock_guard lock(dataMutex);
    extraOwners.clear();
    objects.swap(oldObjects);
    codecs.swap(oldCodecs);
}

namespace sdk::ExtraData::detail {
    static bool Register(Codec codec, bool shared, void(*assign)(void*, void*) = nullptr) {
        if (codec.name.empty() || codec.name.size() > 255) return false;
        std::lock_guard lock(dataMutex);
        if (shuttingDown) return false;
        auto existing = codecs.find(codec.name);
        if (existing != codecs.end()) return shared && sharedTypes.contains(codec.type) &&
            existing->second.type == codec.type && existing->second.save == codec.save;
        for (auto& [name, existing] : codecs) {
            if (existing.type == codec.type) return false;
        }
        auto name = codec.name;
        if (shared) { sharedTypes.emplace(codec.type, assign); ModNet::Enable(); }
        codecs.emplace(std::move(name), std::move(codec));
        return true;
    }

    bool RegisterCodec(Codec codec) { return Register(std::move(codec), false); }
    bool RegisterSharedCodec(Codec codec, void(*assign)(void*, void*)) { return Register(std::move(codec), true, assign); }

    static auto AttachedCodecs(std::shared_ptr<void>& owner) {
        std::vector<std::pair<Codec, std::shared_ptr<void>>> entries;
        std::lock_guard lock(dataMutex);
        auto found = objects.find(owner.get());
        if (found == objects.end() || found->second.lifetime.expired()) return entries;
        for (auto& [name, codec] : codecs) {
            auto extra = found->second.extras.find({codec.type});
            if (extra != found->second.extras.end()) entries.emplace_back(codec, extra->second);
        }
        return entries;
    }

    Records Write(std::shared_ptr<void> owner, bool network) {
        Records result;
        for (auto& [codec, data] : AttachedCodecs(owner)) {
            if (network ? codec.replicate : codec.save) result.emplace(codec.name, codec.write(data.get()));
        }
        return result;
    }

    static std::shared_ptr<void> Acquire(std::shared_ptr<void>, bool, const DataKey&,
        std::shared_ptr<void>(*)(), bool* created = nullptr, std::shared_ptr<void> initial = {});
    static std::optional<SharedRecord> GetRecord(void*, const std::string&, bool* shared = nullptr);
    void Read(std::shared_ptr<void> owner, const Records& records, bool network, bool inventory) {
        if (!owner) return;
        for (auto& [name, bytes] : records) {
            Codec codec;
            {
                std::lock_guard lock(dataMutex);
                auto found = codecs.find(name);
                if (found == codecs.end() || !(network ? found->second.replicate : found->second.save)) continue;
                codec = found->second;
            }
            auto data = Acquire(owner, inventory, {codec.type}, codec.create);
            if (!data) continue;
            if (network) {
                std::lock_guard lock(dataMutex);
                auto object = objects.find(owner.get());
                if (object == objects.end()) continue;
                auto& received = object->second.received;
                auto last = received.find(name);
                if (last != received.end() && last->second == bytes) continue;
            }
            try { codec.read(data.get(), bytes); }
            catch (const std::exception& error) {
                extraDataLogger.LogError("Could not read " + name + ": " + error.what());
                continue;
            }
            if (!network) {
                if (auto record = GetRecord(data.get(), codec.type)) SubmitRecord(*record, false);
            }
            if (network) {
                std::lock_guard lock(dataMutex);
                // clearData can remove the owner before the mod's read callback returns
                auto object = objects.find(owner.get());
                if (object != objects.end()) object->second.received[name] = bytes;
            }
        }
    }

    bool HasReplicatedData() {
        std::lock_guard lock(dataMutex);
        if (objects.empty()) return false;
        for (auto& [name, codec] : codecs) {
            if (!codec.replicate) continue;
            for (auto& [address, object] : objects)
                if (object.extras.contains({codec.type}) && !object.lifetime.expired()) return true;
        }
        return false;
    }

    bool CopyData(std::shared_ptr<void> from, std::shared_ptr<void> to, std::string type) {
        if (!from || !to || from == to) return false;
        bool copied = false;
        for (auto& [codec, data] : AttachedCodecs(from)) {
            if (!codec.copy || (!type.empty() && type != codec.type)) continue;
            if (auto dest = AttachData(to, codec.type, codec.create)) {
                codec.copy(data.get(), dest.get());
                copied = true;
            }
        }
        return copied;
    }

    std::shared_ptr<void> GetLifetime(Entity* owner) {
        if (!owner) return {};
        return owner->weak_from_this().lock();
    }

    std::shared_ptr<void> GetLifetime(Inventory* owner) {
        if (!owner) return {};
        auto player = owner->player.lock();
        if (!player || &player->inventory != owner) return {};
        return std::shared_ptr<Inventory>(player, owner);
    }

    std::shared_ptr<void> FindData(std::shared_ptr<void> lifetime, std::string type) {
        if (!lifetime) return {};
        std::lock_guard lock(dataMutex);
        auto found = objects.find(lifetime.get());
        if (found == objects.end() || found->second.lifetime.expired()) return {};
        auto extra = found->second.extras.find({type});
        if (extra == found->second.extras.end()) return {};
        return extra->second;
    }

    static std::shared_ptr<void> Acquire(std::shared_ptr<void> lifetime, bool inventory, const DataKey& type,
        std::shared_ptr<void>(*create)(), bool* created, std::shared_ptr<void> initial) {
        if (!lifetime) return {};
        decltype(objects)::node_type oldData;
        std::shared_ptr<void> data;
        auto key = std::make_pair(lifetime.get(), type);
        auto thread = GetCurrentThreadId();
        std::unique_lock lock(dataMutex);

        if (!create) {
            auto object = objects.find(lifetime.get());
            if (object == objects.end() || object->second.lifetime.expired()) return {};
            auto found = object->second.extras.find(type);
            return found == object->second.extras.end() ? nullptr : found->second;
        }
        while (!shuttingDown && creating.contains(key)) {
            // A constructor can attach another type, but can't wait for one already being constructed
            for (auto& [pending, creator] : creating)
                if (creator == thread)
                    throw std::runtime_error("Can't wait for extra data from an extra data constructor");
            dataReady.wait(lock);
        }
        if (shuttingDown) return {};

        auto found = objects.find(lifetime.get());
        if (found != objects.end()) {
            if (!found->second.lifetime.expired()) {
                auto extra = found->second.extras.find(type);
                if (extra != found->second.extras.end()) return extra->second;
            } else {
                // The game can allocate a new object at the same address
                oldData = UnlinkExtras(found);
            }
        }

        creating.emplace(key, thread);
        lock.unlock();
        try {
            // The constructor can call Attach again
            data = initial ? std::move(initial) : create();
            lock.lock();
            if (!shuttingDown) {
                LinkExtra(lifetime, type, data, inventory);
                if (created) *created = true;
            }
        } catch (...) {
            if (!lock.owns_lock()) lock.lock();
            creating.erase(key);
            dataReady.notify_all();
            throw;
        }
        creating.erase(key);
        dataReady.notify_all();
        if (shuttingDown) return {};
        return data;
    }

    std::shared_ptr<void> AttachData(std::shared_ptr<void> lifetime, std::string type, std::shared_ptr<void>(*create)()) {
        return Acquire(std::move(lifetime), false, {std::move(type)}, create);
    }

    static std::optional<SharedRecord> GetRecord(void* extra, const std::string& type, bool* shared) {
        std::lock_guard lock(dataMutex);
        bool registered = sharedTypes.contains(type);
        if (shared) *shared = registered;
        if (!registered) return {};
        auto address = extraOwners.find(extra);
        if (address == extraOwners.end()) return {};
        auto object = objects.find(address->second);
        if (object == objects.end()) return {};
        auto owner = object->second.lifetime.lock();
        if (!owner) return {};
        for (auto& [key, data] : object->second.extras) {
            if (key.local || key.type != type || data.get() != extra) continue;
            auto player = key.player.lock();
            if (key.HasPlayer() && !player) return {};
            for (auto& [name, codec] : codecs) {
                if (codec.type == type) return SharedRecord{owner, object->second.inventory, player, name, data, codec};
            }
        }
        return {};
    }

    bool Publish(std::shared_ptr<void> data, std::string type) {
        auto record = GetRecord(data.get(), type);
        return record && ModNet::Publish(*record, data);
    }

    bool CanDeliver(const std::shared_ptr<void>& owner, void* data) {
        std::lock_guard lock(dataMutex);
        auto found = extraOwners.find(data);
        return !shuttingDown && found != extraOwners.end() && found->second == owner.get();
    }

    bool CacheHandle(const std::shared_ptr<void>& handle) {
        std::lock_guard lock(dataMutex);
        auto found = extraOwners.find(handle.get());
        if (found == extraOwners.end()) return false;
        for (auto& [key, data] : objects.at(found->second).extras) {
            if (data.get() == handle.get()) {
                data = handle;
                return true;
            }
        }
        return false;
    }

    static std::shared_ptr<void> AccessData(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
        bool local, std::string type, std::shared_ptr<void>(*create)(), ReadyCallback callback) {
        auto data = Acquire(owner, inventory, {type, player, local}, create);
        if (!data && create) throw std::runtime_error("Couldn't attach extra data to this owner");
        if (!data) return {};
        if (!local) {
            // The network can call back into storage when it receives the initial value
            bool shared;
            if (auto record = GetRecord(data.get(), type, &shared))
                return ModNet::Access(*record, create != nullptr, std::move(callback));
            if (shared) return {};
        }
        if (callback) ModNet::WhenLocal(owner, player, data, std::move(callback));
        return data;
    }

    std::shared_ptr<void> KeyedData(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
        bool local, std::string type, std::shared_ptr<void>(*create)()) {
        return AccessData(std::move(owner), inventory, std::move(player), local, std::move(type), create, {});
    }

    void WhenData(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
        bool local, std::string type, std::shared_ptr<void>(*create)(), ReadyCallback callback) {
        AccessData(std::move(owner), inventory, std::move(player), local, std::move(type), create, std::move(callback));
    }

    std::shared_ptr<void> ApplyRecord(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
        std::string name, std::string_view bytes, bool create) {
        Codec codec;
        void(*assign)(void*, void*);
        {
            std::lock_guard lock(dataMutex);
            auto found = codecs.find(name);
            if (found == codecs.end() || !sharedTypes.contains(found->second.type)) return {};
            codec = found->second;
            assign = sharedTypes.at(codec.type);
        }
        try {
            if (create) {
                if (auto data = Acquire(owner, inventory, {codec.type, player}, nullptr)) return data;
            }
            auto decoded = codec.create();
            codec.read(decoded.get(), bytes);
            bool added = false;
            auto data = Acquire(owner, inventory, {codec.type, player}, codec.create, &added, decoded);
            if (!data) return {};
            if (!added && !create) {
                if (assign) assign(decoded.get(), data.get());
                else codec.copy(decoded.get(), data.get());
            }
            return data;
        } catch (const std::exception& error) {
            extraDataLogger.LogError("Could not apply " + name + ": " + error.what());
            return {};
        }
    }

    Records WriteScopes(std::shared_ptr<void> owner, const SavedPlayers& players) {
        std::vector<std::pair<Records, std::pair<Codec, std::shared_ptr<void>>>> entries;
        {
            std::lock_guard lock(dataMutex);
            auto found = objects.find(owner.get());
            if (found == objects.end()) return {};
            for (auto& [key, data] : found->second.extras) {
                if (!key.local && !key.HasPlayer()) continue;
                Records scope;
                if (key.local) scope["local"] = "1";
                if (key.HasPlayer()) {
                    auto player = key.player.lock();
                    auto slot = std::find(players.begin(), players.end(), player);
                    if (!player || slot == players.end()) continue;
                    scope["player"] = std::to_string(slot - players.begin());
                }
                for (auto& [name, codec] : codecs) {
                    if (codec.type != key.type || !codec.save) continue;
                    scope["name"] = name;
                    entries.push_back({scope, {codec, data}});
                }
            }
        }
        Records result;
        for (auto& [scope, entry] : entries) result.emplace(Pack(scope), entry.first.write(entry.second.get()));
        return result;
    }

    void ReadScopes(std::shared_ptr<void> owner, bool inventory, const Records& records, const SavedPlayers& players) {
        for (auto& [packed, bytes] : records) {
            Records scope;
            if (!Unpack(packed, scope) || !scope.contains("name")) continue;
            Codec codec;
            {
                std::lock_guard lock(dataMutex);
                auto found = codecs.find(scope.at("name"));
                if (found == codecs.end() || !found->second.save) continue;
                codec = found->second;
            }
            auto slot = scope.find("player");
            std::shared_ptr<::Player> player;
            if (slot != scope.end()) {
                size_t index = 0;
                auto [end, error] = std::from_chars(slot->second.data(), slot->second.data() + slot->second.size(), index);
                if (error != std::errc{} || end != slot->second.data() + slot->second.size() ||
                    index >= players.size() || !(player = players[index])) continue;
            }
            bool local = scope.contains("local");
            if (!player && !local) continue;
            auto data = Acquire(owner, inventory, {codec.type, player, local}, codec.create);
            if (!data) continue;
            try { codec.read(data.get(), bytes); }
            catch (const std::exception& error) { extraDataLogger.LogError(error.what()); continue; }
            if (!local) {
                if (auto record = GetRecord(data.get(), codec.type)) SubmitRecord(*record, false);
            }
        }
    }

    std::shared_ptr<void> FindOwner(void* extra, std::string type) {
        std::lock_guard lock(dataMutex);
        auto address = extraOwners.find(extra);
        if (address == extraOwners.end()) return {};
        auto object = objects.find(address->second);
        if (object == objects.end()) return {};
        for (auto& [key, data] : object->second.extras)
            if (key.type == type && data.get() == extra)
                return object->second.lifetime.lock();
        return {};
    }
}

namespace sdk::ExtraData {
    sigslot::signal<> OnShutdown;

    void InitExtraData() {
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2151A0), copyItemDetour, reinterpret_cast<void**>(&copyItem));
        static SafetyHookMid entityDestroyHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1A7880), entityDestroyDetour);
        static SafetyHookMid inventoryDestroyHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x209130), inventoryDestroyDetour);

        auto gameAtExit = reinterpret_cast<int(__cdecl*)(void(__cdecl*)())>(moduleBaseAddress + 0x4CD34E);
        if (gameAtExit(clearData) != 0) {
            extraDataLogger.LogError("Couldn't register extra data cleanup!");
            ExitProcess(1);
        }
    }

    SDK_REGISTER(InitExtraData);
}
