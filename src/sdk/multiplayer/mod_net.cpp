#include <mod_net.h>
#include <Acolyte/net.h>
#include <Acolyte/ui.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <extra_storage.h>
#include "multiplayer.h"
#include <atomic>
#include <deque>
#include <mutex>
#include <random>

namespace Extra = sdk::ExtraData::detail;
namespace Net = sdk::Net;
using Net::detail::Argument;
using Net::detail::Arguments;
using Net::detail::Route;

static Logger netLogger("Acolyte");
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static constexpr uint32_t channelTag = 0x354e4341; // ACN5
static constexpr size_t maxQueue = 4 * 1024 * 1024;
static constexpr size_t maxMessage = Extra::maxRecordBytes;
static constexpr size_t chunkSize = 640;
static constexpr size_t maxRecords = 4096;
static constexpr size_t maxCalls = 256;
static std::recursive_mutex netMutex;
// An RPC or codec can call Attach while the network is already locked on this thread
// Run its callbacks after the outermost lock releases the game state
class NetworkLock {
    using Task = std::move_only_function<void()>;
    static inline thread_local NetworkLock* outer;
    std::unique_lock<std::recursive_mutex> lock{netMutex};
    std::vector<Task> callbacks;
    static void Run(Task& task) noexcept {
        try { task(); }
        catch (const std::exception& error) { netLogger.LogError("Extra data callback failed", error.what()); }
        catch (...) { netLogger.LogError("Extra data callback failed"); }
    }
public:
    NetworkLock() { if (!outer) outer = this; }
    ~NetworkLock() {
        if (outer != this) return;
        outer = nullptr;
        lock.unlock();
        for (auto& task : callbacks) Run(task);
    }
    static void After(Task task) {
        if (outer) outer->callbacks.push_back(std::move(task));
        else Run(task);
    }
};

static std::atomic<bool> host{true}, enabled{false};
void ModNet::Enable() { enabled = true; }
static thread_local HMODULE registering;
static thread_local std::string moduleName;
static thread_local bool serverCallback;

struct RegisteredRpc {
    std::string name;
    Net::detail::Dispatch invoke;
    HMODULE module;
};
static std::map<void*, RegisteredRpc> functions;
static std::map<std::string, RegisteredRpc> names;

void ModNet::RegisterModule(HMODULE module, std::string name, void(__cdecl* load)()) {
    registering = module;
    moduleName = std::move(name);
    try { load(); }
    catch (...) {
        NetworkLock lock;
        std::erase_if(names, [module](auto& e) { return e.second.module == module; });
        std::erase_if(functions, [module](auto& e) { return e.second.module == module; });
        registering = nullptr;
        moduleName.clear();
        throw;
    }
    registering = nullptr;
    moduleName.clear();
}

bool Net::detail::RegisterRpc(void* function, std::string name, Dispatch invoke) {
    HMODULE module;
    if (!registering || !invoke || !function || name.empty() || name.size() > 512 ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(function), &module) || module != registering) return false;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(invoke), &module) || module != registering) return false;
    RegisteredRpc rpc{moduleName + "/" + name, invoke, module};
    NetworkLock lock;
    if (names.contains(rpc.name) || functions.contains(function)) return false;
    functions.emplace(function, rpc);
    names.emplace(rpc.name, rpc);
    ModNet::Enable();
    return true;
}

static uint64_t NextId() {
    static uint64_t next = uint64_t(std::random_device{}()) << 32;
    return ++next;
}

struct Objects {
    using Weak = std::weak_ptr<Entity>;
    std::map<Weak, uint64_t, std::owner_less<Weak>> ids;
    std::map<uint64_t, Weak> objects;
    uint64_t Find(const std::shared_ptr<Entity>& object) const {
        auto it = ids.find(object);
        return it == ids.end() ? 0 : it->second;
    }
    std::shared_ptr<Entity> Find(uint64_t id) const {
        auto it = objects.find(id);
        return it == objects.end() ? nullptr : it->second.lock();
    }
    bool Bind(uint64_t id, const std::shared_ptr<Entity>& object) {
        auto old = ids.find(object);
        if (old != ids.end()) return old->second == id;
        // A replacement object must get its own token, even when its native ID and type match
        auto previous = objects.find(id);
        if (previous != objects.end() && !previous->second.expired()) return false;
        ids.emplace(object, id);
        objects[id] = object;
        return true;
    }
    uint64_t Mint(const std::shared_ptr<Entity>& object) {
        if (!object) return 0;
        if (auto id = Find(object)) return id;
        auto id = NextId();
        Bind(id, object);
        return id;
    }
    void Sweep() {
        std::erase_if(ids, [](auto& entry) { return entry.first.expired(); });
        std::erase_if(objects, [](auto& entry) { return entry.second.expired(); });
    }
};

static Objects authority, replica;

struct RecordKey {
    uint64_t object = 0, player = 0;
    bool inventory = false;
    std::string name;
    auto operator<=>(const RecordKey&) const = default;
};

// An Attachment keeps its existing layout. Its shared pointer also remembers the incarnation
// that supplied the data, so a handle kept across a reconnect can't publish to a replacement
struct SharedHandle {
    std::shared_ptr<void> data;
    uint64_t object, player, connection;
    uint32_t world;
    bool server;
    void operator()(void*) const noexcept {}
};

static std::shared_ptr<void> Storage(const std::shared_ptr<void>& data) {
    if (auto existing = std::get_deleter<SharedHandle>(data)) return existing->data;
    return data;
}

struct WhenAttached {
    std::weak_ptr<void> owner;
    std::weak_ptr<Entity> object;
    std::weak_ptr<Player> player;
    bool keyed;
    uint64_t objectId, playerId;
    Extra::ReadyCallback callback;
};
using Waiters = std::map<std::weak_ptr<void>, std::vector<WhenAttached>, std::owner_less<std::weak_ptr<void>>>;
static Waiters waiters;
static std::atomic<uint64_t> localRun;
static void FinishAttachments(const RecordKey& key, const std::shared_ptr<void>& data);

struct Packet {
    enum Kind : uint8_t { Create, Publish, Accepted, Call, Retire, Hydrate } kind{};
    RecordKey key;
    uint64_t operation = 0, sender = 0, revision = 0;
    std::string bytes;
    std::vector<std::pair<uint64_t, std::string>> args;
};

static size_t WireSize(const Packet& packet) {
    size_t size = 51 + packet.key.name.size() + packet.bytes.size();
    for (auto& [id, bytes] : packet.args) size += 12 + bytes.size();
    return size;
}

template<class Range, class Size>
static bool Fits(const Range& entries, size_t bytes, Size size) {
    if (bytes > maxQueue) return false;
    for (auto& entry : entries) {
        auto n = size(entry);
        if (n > maxQueue - bytes) return false;
        bytes += n;
    }
    return true;
}

static std::string Pack(const Packet& p) {
    std::string bytes;
    Extra::Number(bytes, uint8_t(p.kind));
    Extra::Number(bytes, p.key.object);
    Extra::Number(bytes, p.key.player);
    Extra::Number(bytes, uint8_t(p.key.inventory));
    Extra::Blob(bytes, p.key.name);
    Extra::Number(bytes, p.operation);
    Extra::Number(bytes, p.sender);
    Extra::Number(bytes, p.revision);
    Extra::Blob(bytes, p.bytes);
    Extra::Number(bytes, uint8_t(p.args.size()));
    for (auto& [id, arg] : p.args) {
        Extra::Number(bytes, id);
        Extra::Blob(bytes, arg);
    }
    return bytes;
}

static bool Unpack(std::string_view bytes, Packet& p) {
    uint8_t kind, inventory, count;
    std::string_view name, value;
    if (!Extra::Number(bytes, kind) || kind > Packet::Hydrate ||
        !Extra::Number(bytes, p.key.object) || !Extra::Number(bytes, p.key.player) ||
        !Extra::Number(bytes, inventory) || inventory > 1 || !Extra::Blob(bytes, name) ||
        name.empty() || name.size() > 1024 || !Extra::Number(bytes, p.operation) ||
        !Extra::Number(bytes, p.sender) || !Extra::Number(bytes, p.revision) ||
        !Extra::Blob(bytes, value) || !Extra::Number(bytes, count) || count > 32) return false;
    p.kind = Packet::Kind(kind);
    p.key.inventory = inventory != 0;
    p.key.name.assign(name);
    p.bytes.assign(value);
    if (kind != Packet::Call && (count || !p.key.object)) return false;
    if (kind == Packet::Call && (p.key.object || p.key.player || !value.empty())) return false;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t id;
        if (!Extra::Number(bytes, id) || !Extra::Blob(bytes, value) || (id && !value.empty())) return false;
        p.args.emplace_back(id, value);
    }
    return bytes.empty();
}

// Each direction acknowledges the contiguous bytes it read. Dropped and repeated native snapshots
// can slow the transfer, but they cannot invoke a callback twice
struct Pipe {
    std::deque<std::string> out;
    size_t queued = 0;
    uint32_t sending = 1, sentOffset = 0, reading = 1;
    std::string in;
    bool Push(const Packet& packet) {
        if (out.size() >= maxCalls) return false;
        try {
            auto bytes = Pack(packet);
            if (bytes.size() > maxQueue - queued) return false;
            out.push_back(std::move(bytes));
            queued += out.back().size();
            return true;
        } catch (const std::length_error&) { return false; }
    }
    void Write(std::string& bytes, size_t room) {
        Extra::Number(bytes, reading);
        Extra::Number(bytes, uint32_t(in.size()));
        Extra::Number(bytes, sending);
        Extra::Number(bytes, sentOffset);
        uint32_t size = out.empty() ? 0 : uint32_t(out.front().size());
        Extra::Number(bytes, size);
        if (size) bytes.append(out.front(), sentOffset, (std::min)(room, size_t(size - sentOffset)));
    }
    bool Read(std::string_view bytes, std::string& complete) {
        uint32_t ack, offset, seq, pos, size;
        if (!Extra::Number(bytes, ack) || !Extra::Number(bytes, offset) || !Extra::Number(bytes, seq) ||
            !Extra::Number(bytes, pos) || !Extra::Number(bytes, size) || size > maxMessage || pos > size ||
            bytes.size() > size - pos) return false;
        if (!out.empty()) {
            if (ack == sending + 1u && !offset) {
                queued -= out.front().size();
                out.pop_front();
                ++sending;
                sentOffset = 0;
            } else if (ack == sending && offset >= sentOffset && offset < out.front().size()) sentOffset = offset;
        }
        if (!size || seq != reading || pos != in.size()) return true;
        in.append(bytes);
        if (in.size() == size) {
            complete.swap(in);
            ++reading;
        }
        return true;
    }
};

struct Link {
    uint64_t token = 0, peerId = 0;
    size_t rosterCursor = 0;
    uint32_t world = 1, generation = 0;
    std::array<uint64_t, 4> replacements{};
    ClientConnectionData* connection = nullptr;
    std::weak_ptr<Player> player;
    Pipe pipe;
    struct Identity { uint64_t token = 0; uint32_t born = 0; };
    std::map<int, Identity> nativeIds;
    std::set<uint64_t> retiring, present;
    size_t cursor = 0;
    std::map<RecordKey, uint64_t> sent, processed;
    std::set<RecordKey> originated, hydrate;
};
static std::array<Link, Multiplayer::playerSlots> links;
static Pipe clientPipe;
static uint64_t connectionToken, nextOperation, revision;
static uint32_t clientWorld = 1, clientGeneration;
static std::map<RecordKey, Packet> accepted, waiting;
struct AppliedRecord {
    uint64_t revision;
    std::weak_ptr<void> data;
};
static std::map<RecordKey, AppliedRecord> applied;
struct RequestTarget { uint64_t object, player; };
static std::map<std::weak_ptr<void>, RequestTarget, std::owner_less<std::weak_ptr<void>>> requested;
static std::vector<Net::Peer> clientPlayers, serverPlayers;
struct PeerBinding { uint64_t id = 0, object = 0, steam = 0; };
static std::array<PeerBinding, Multiplayer::playerSlots> peerBindings;
static Client* activeClient;
static Server* activeServer;
static bool clientAuthenticated;
static DWORD serverThread, clientThread;
static std::atomic<bool> networking{false};

struct Pending {
    Packet packet;
    std::weak_ptr<Entity> object, player;
    std::weak_ptr<void> storage;
    bool keyed = false, server = false;
    uint64_t target = 0;
    Route route{};
    std::vector<std::weak_ptr<Entity>> arguments;
    std::vector<bool> references;
};
static std::deque<Pending> pending;
static std::deque<Packet> incomingCalls;
struct Edit {
    std::weak_ptr<void> data;
    std::function<std::string(void*)> write;
    uint64_t operation;
    std::string snapshot;
};
static std::map<RecordKey, Edit> edits;
static std::map<uint64_t, Edit> unboundEdits;
static uint64_t localPeerId;
static std::map<std::weak_ptr<Entity>, uint32_t, std::owner_less<std::weak_ptr<Entity>>> appeared;
static uint64_t retiredConnection;
// Items stay reachable through the equipment vector and containers even when they leave the grid
struct NativeObject {
    std::shared_ptr<Entity> object;
    std::shared_ptr<Player> carrier;
};
using NativeObjects = std::map<int, NativeObject>;

static void AddObject(NativeObjects& objects, const std::shared_ptr<Entity>& entity, std::shared_ptr<Player> carrier = {}) {
    if (!entity || entity->netId < 0 || entity->netId >= 1023) return;
    auto [it, added] = objects.try_emplace(entity->netId, NativeObject{entity, carrier});
    if (added) return;
    if (it->second.object != entity || (carrier && it->second.carrier && it->second.carrier != carrier)) {
        it->second = {};
    } else if (carrier) it->second.carrier = std::move(carrier);
}

static void AddCarried(NativeObjects& objects, const std::shared_ptr<Player>& player) {
    std::vector<std::shared_ptr<Item>> items;
    auto& inventory = player->inventory;
    if (inventory.items) {
        for (int x = 0; x < 7; ++x)
            for (int y = 0; y < 5; ++y) items.push_back(inventory.items[x][y]);
    }
    items.insert(items.end(), inventory.equipment.begin(), inventory.equipment.end());
    items.push_back(inventory.currMeleeItem);
    items.push_back(inventory.currRangeItem);
    items.push_back(inventory.unarmedItem);
    std::set<Item*> seen;
    for (size_t i = 0; i < items.size(); ++i) {
        auto item = items[i];
        if (!item || !seen.insert(item.get()).second) continue;
        AddObject(objects, item, player);
        for (auto& child : item->storedItems) items.push_back(child.lock());
    }
}

static NativeObjects Observe(Client& client) {
    NativeObjects objects;
    for (auto& [id, entity] : client.netEntities) {
        if (entity && entity->netId == id) AddObject(objects, entity);
    }
    for (auto& player : client.gameEngine.players)
        if (player) AddCarried(objects, player);
    for (auto& [id, entry] : objects) {
        if (entry.object) appeared.try_emplace(entry.object, client.netChan.incomingSequence);
    }
    return objects;
}

bool Net::IsHost() { return serverCallback || host.load(); }
std::vector<Net::Peer> Net::Players() {
    NetworkLock lock;
    return serverCallback || (serverThread != clientThread && GetCurrentThreadId() == serverThread) ? serverPlayers : clientPlayers;
}

static Net::Peer PlayerInfo(uint64_t id, bool server) {
    auto& list = server ? serverPlayers : clientPlayers;
    auto it = std::ranges::find(list, id, &Net::Peer::id);
    return it == list.end() ? Net::Peer{} : *it;
}

static std::shared_ptr<void> Owner(const RecordKey& key, const std::shared_ptr<Entity>& object) {
    if (!key.inventory) return object;
    if (object->type != TYPE_PLAYER) return {};
    return std::shared_ptr<void>(object, &static_cast<Player*>(object.get())->inventory);
}

static std::shared_ptr<void> Apply(const Packet& packet, Objects& objects, bool creation) {
    auto object = objects.Find(packet.key.object);
    auto secondary = objects.Find(packet.key.player);
    if (!object || (packet.key.player && (!secondary || secondary->type != TYPE_PLAYER))) return {};
    auto owner = Owner(packet.key, object);
    if (!owner) return {};
    return Extra::ApplyRecord(owner, packet.key.inventory, std::static_pointer_cast<Player>(secondary),
        packet.key.name, packet.bytes, creation);
}

static void ReceiveAccepted(const Packet& packet) {
    if (auto it = applied.find(packet.key); it != applied.end() && !it->second.data.expired() &&
        (it->second.revision > packet.revision || (it->second.revision == packet.revision && packet.kind != Packet::Hydrate))) return;
    auto edit = edits.find(packet.key);
    if (edit != edits.end()) {
        // Each recipient gets its own acknowledgement, even if another player's update replaced its echo
        if (packet.operation < edit->second.operation) return;
        auto data = edit->second.data.lock();
        bool changed = false;
        try { changed = data && edit->second.write(data.get()) != edit->second.snapshot; }
        catch (const std::exception&) { changed = true; }
        edits.erase(edit);
        if (changed && packet.kind != Packet::Hydrate) {
            applied[packet.key] = {packet.revision, data};
            return;
        }
    }
    if (!replica.Find(packet.key.object) || (packet.key.player && !replica.Find(packet.key.player))) {
        if (waiting.size() >= maxRecords && !waiting.contains(packet.key)) return;
        if (!Fits(waiting, WireSize(packet), [&](auto& e) { return e.first == packet.key ? size_t(0) : WireSize(e.second); })) return;
        auto& previous = waiting[packet.key];
        if (previous.revision < packet.revision) previous = packet;
        return;
    }
    if (auto data = Apply(packet, replica, false)) {
        auto storage = Storage(data);
        applied[packet.key] = {packet.revision, storage};
        requested.erase(storage);
        FinishAttachments(packet.key, data);
    }
}

static bool Accept(Packet packet, uint64_t sender, bool alreadyApplied) {
    auto it = accepted.find(packet.key);
    if (packet.kind == Packet::Create && it != accepted.end()) return true;
    if (it == accepted.end() && accepted.size() == maxRecords) return false;
    if (!Fits(accepted, WireSize(packet), [&](auto& e) { return e.first == packet.key ? size_t(0) : WireSize(e.second); })) return false;
    if (!alreadyApplied && !Apply(packet, authority, packet.kind == Packet::Create)) return false;
    packet.kind = Packet::Accepted;
    packet.sender = sender;
    packet.revision = ++revision;
    accepted.insert_or_assign(packet.key, std::move(packet));
    return true;
}

static bool Invoke(const Packet& packet, Objects& objects, Net::Peer sender, bool server) {
    auto function = names.find(packet.key.name);
    if (function == names.end()) return false;
    Arguments args;
    for (auto& [id, bytes] : packet.args) {
        auto ref = objects.Find(id);
        if (id && !ref) return false;
        args.push_back({std::move(ref), bytes});
    }
    auto previous = std::exchange(serverCallback, server);
    bool ok = false;
    try { ok = function->second.invoke(args, {std::move(sender)}); }
    catch (const std::exception& error) { netLogger.LogError("RPC " + packet.key.name + ": " + error.what()); }
    serverCallback = previous;
    return ok;
}

static bool Fanout(const Packet& packet, uint64_t target) {
    std::vector<Link*> recipients;
    auto bytes = WireSize(packet);
    if (bytes > maxMessage) return false;
    for (auto& link : links) {
        if (!link.token || !link.connection || !link.connection->active || (target && link.peerId != target)) continue;
        if (link.pipe.out.size() >= maxCalls || bytes > maxQueue - link.pipe.queued) return false;
        recipients.push_back(&link);
    }
    for (auto* link : recipients) link->pipe.Push(packet);
    return !recipients.empty();
}

static bool Resolve(Pending& entry, Objects& objects) {
    auto resolve = [&](std::weak_ptr<Entity>& ref) {
        auto object = ref.lock();
        return objects.Find(object);
    };
    if (entry.packet.kind != Packet::Call) {
        entry.packet.key.object = resolve(entry.object);
        if (!entry.packet.key.object) return false;
        if (entry.keyed) {
            entry.packet.key.player = resolve(entry.player);
            if (!entry.packet.key.player) return false;
        }
    }
    for (size_t i = 0; i < entry.arguments.size(); ++i) {
        if (!entry.references[i]) continue;
        auto id = resolve(entry.arguments[i]);
        if (!id) return false;
        entry.packet.args[i].first = id;
    }
    return true;
}

static void Flush(bool server) {
    // Callbacks may queue more work. Move this batch out before dispatching
    std::deque<Pending> batch;
    batch.swap(pending);
    for (auto& entry : batch) {
        bool expired = (entry.packet.kind != Packet::Call && entry.object.expired()) ||
            (entry.keyed && entry.player.expired());
        for (size_t i = 0; i < entry.arguments.size(); ++i)
            if (entry.references[i] && entry.arguments[i].expired()) expired = true;
        if (expired) { unboundEdits.erase(entry.packet.operation); continue; }
        if (entry.server != server || !Resolve(entry, server ? authority : replica)) {
            pending.push_back(std::move(entry));
            continue;
        }
        auto& packet = entry.packet;
        if (!server) {
            if (!clientPipe.Push(packet)) { pending.push_back(std::move(entry)); continue; }
            if (packet.kind == Packet::Create) {
                auto request = requested.find(entry.storage);
                if (request != requested.end()) request->second = {packet.key.object, packet.key.player};
            }
            auto edit = unboundEdits.find(packet.operation);
            if (edit != unboundEdits.end()) {
                edits.insert_or_assign(packet.key, std::move(edit->second));
                unboundEdits.erase(edit);
            }
        } else if (packet.kind != Packet::Call) Accept(packet, localPeerId, true);
        else if (entry.route == Route::Server) Invoke(packet, authority, PlayerInfo(localPeerId, true), true);
        else Fanout(packet, entry.target);
    }
}

static std::shared_ptr<Entity> Primary(const Extra::SharedRecord& record) {
    if (!record.inventory) return std::static_pointer_cast<Entity>(record.owner);
    return static_cast<Inventory*>(record.owner.get())->player.lock();
}

static bool IsAuthority(const std::shared_ptr<Entity>& owner) {
    return host && (!networking || authority.Find(owner) || (!replica.Find(owner) && owner->serverSide));
}

static bool Current(const SharedHandle& stamp, const std::shared_ptr<Entity>& object, const std::shared_ptr<Player>& player) {
    if (!object || stamp.server != IsAuthority(object)) return false;
    auto& objects = stamp.server ? authority : replica;
    return stamp.object && stamp.object == objects.Find(object) && stamp.player == objects.Find(player) &&
        (stamp.server || (stamp.connection == connectionToken && stamp.world == clientWorld));
}

static std::shared_ptr<void> View(const std::shared_ptr<void>& data, const RecordKey& key, bool server) {
    uint64_t connection = server ? 0 : connectionToken;
    uint32_t world = server ? 0 : clientWorld;
    auto previous = std::get_deleter<SharedHandle>(data);
    if (previous && previous->object == key.object && previous->player == key.player && previous->server == server &&
        previous->connection == connection && previous->world == world) return data;
    auto view = std::shared_ptr<void>(data.get(), SharedHandle{Storage(data), key.object, key.player, connection, world, server});
    return Extra::CacheHandle(view) ? view : nullptr;
}

static void Deliver(WhenAttached entry, std::shared_ptr<void> handle) {
    NetworkLock::After([entry = std::move(entry), handle = std::move(handle), run = localRun.load()]() mutable {
        auto owner = entry.owner.lock();
        auto player = entry.player.lock();
        if (!handle || !owner || (entry.keyed && !player) || !Extra::CanDeliver(owner, handle.get())) return;
        if (auto stamp = std::get_deleter<SharedHandle>(handle)) {
            NetworkLock lock;
            if (!Current(*stamp, entry.object.lock(), player)) return;
        } else if (run != localRun) return;
        entry.callback(std::move(handle));
    });
}

void ModNet::WhenLocal(const std::shared_ptr<void>& owner, const std::shared_ptr<Player>& player,
    std::shared_ptr<void> data, Extra::ReadyCallback callback) {
    Deliver({owner, {}, player, bool(player), 0, 0, std::move(callback)}, std::move(data));
}

static void FinishAttachments(const RecordKey& key, const std::shared_ptr<void>& data) {
    auto found = waiters.extract(Storage(data));
    if (found.empty()) return;
    auto handle = View(data, key, false);
    for (auto& waiter : found.mapped()) {
        if ((!waiter.objectId || waiter.objectId == key.object) && (!waiter.playerId || waiter.playerId == key.player))
            Deliver(std::move(waiter), handle);
    }
}

static void DiscardWaiters() {
    if (!waiters.empty()) NetworkLock::After([unused = std::exchange(waiters, {})] {});
}

static void RetireAttachmentRequests(uint64_t id) {
    if (!id) return;
    std::erase_if(pending, [id](const Pending& entry) {
        if (entry.packet.kind != Packet::Create) return false;
        auto request = requested.find(entry.storage);
        return request != requested.end() && (request->second.object == id || request->second.player == id);
    });
    std::erase_if(requested, [id](const auto& entry) {
        if (entry.second.object != id && entry.second.player != id) return false;
        auto found = waiters.extract(entry.first);
        if (!found.empty()) NetworkLock::After([unused = std::move(found)] {});
        return true;
    });
}

void ModNet::CancelAttachments() {
    NetworkLock lock;
    ++localRun;
    DiscardWaiters();
    requested.clear();
}

std::shared_ptr<void> ModNet::Access(const Extra::SharedRecord& record, bool attach, Extra::ReadyCallback callback) {
    auto object = Primary(record);
    if (!object) return {};
    NetworkLock lock;
    bool server = IsAuthority(object);
    auto& objects = server ? authority : replica;
    RecordKey key{objects.Find(object), objects.Find(record.player), record.inventory, record.name};
    auto initial = applied.find(key);
    bool hydrated = key.object && (!record.player || key.player) &&
        initial != applied.end() && initial->second.data.lock() == record.data;
    bool exists = server ? accepted.contains(key) : hydrated;
    auto storage = Storage(record.data);
    if (attach && !exists && requested.try_emplace(storage, RequestTarget{key.object, key.player}).second) {
        try {
            if (!Extra::SubmitRecord(record, true)) throw std::runtime_error("Could not share " + record.name);
        } catch (...) {
            requested.erase(storage);
            throw;
        }
        if (server) {
            requested.erase(storage);
            key.object = authority.Find(object);
            key.player = authority.Find(record.player);
        }
    }
    auto handle = server || hydrated ? View(record.data, key, server) : nullptr;
    if (callback) {
        WhenAttached entry{record.owner, object, record.player, bool(record.player), key.object, key.player, std::move(callback)};
        if (handle) Deliver(std::move(entry), handle);
        else waiters[storage].push_back(std::move(entry));
    }
    return handle;
}

bool ModNet::Publish(const Extra::SharedRecord& record, const std::shared_ptr<void>& handle) {
    auto stamp = std::get_deleter<SharedHandle>(handle);
    if (!stamp || stamp->data != record.data) return false;
    NetworkLock lock;
    if (!Current(*stamp, Primary(record), record.player)) return false;
    if (!stamp->server) {
        auto it = applied.find({stamp->object, stamp->player, record.inventory, record.name});
        if (it == applied.end() || it->second.data.lock() != record.data) return false;
    }
    return Extra::SubmitRecord(record, false);
}

bool Extra::SubmitRecord(const SharedRecord& record, bool create) {
    auto object = Primary(record);
    if (!object) return false;
    NetworkLock lock;
    if (networking && !object->networked && !authority.Find(object) && !replica.Find(object) &&
        (object->type != TYPE_PLAYER && (object->type != TYPE_ITEM || object->netId < 0))) return false;
    if (pending.size() >= maxCalls) return false;
    Pending entry;
    entry.server = IsAuthority(object);
    entry.object = object;
    entry.player = record.player;
    if (create) entry.storage = ::Storage(record.data);
    entry.keyed = bool(record.player);
    entry.packet.kind = create ? Packet::Create : Packet::Publish;
    entry.packet.key.inventory = record.inventory;
    entry.packet.key.name = record.name;
    entry.packet.operation = ++nextOperation;
    RecordKey localKey{replica.Find(object), replica.Find(record.player), record.inventory, record.name};
    auto base = applied.find(localKey);
    if (base != applied.end() && base->second.data.lock() == record.data) entry.packet.revision = base->second.revision;
    try { entry.packet.bytes = record.codec.write(record.data.get()); }
    catch (const std::exception&) { return false; }
    if (WireSize(entry.packet) > maxMessage ||
        !Fits(pending, WireSize(entry.packet), [](const auto& e) { return WireSize(e.packet); })) return false;
    if (entry.server) {
        entry.packet.key.object = authority.Mint(object);
        entry.packet.key.player = authority.Mint(record.player);
        return Accept(std::move(entry.packet), localPeerId, true);
    }
    if (!create) unboundEdits.emplace(entry.packet.operation, Edit{
        record.data, record.codec.write, entry.packet.operation, entry.packet.bytes});
    pending.push_back(std::move(entry));
    Flush(false);
    return true;
}
bool Net::detail::Send(Route route, uint64_t target, void* function, Arguments args) {
    NetworkLock lock;
    auto found = functions.find(function);
    if (found == functions.end() || args.size() > 32 || pending.size() >= maxCalls ||
        (route == Route::Client && !target)) return false;
    Pending entry;
    entry.packet.kind = Packet::Call;
    entry.packet.key.name = found->second.name;
    entry.route = route;
    entry.target = target;
    entry.server = serverCallback || (host && !networking);
    bool haveServer = false, haveClient = false;
    for (auto& arg : args) {
        entry.packet.args.emplace_back(0, std::move(arg.bytes));
        entry.arguments.push_back(arg.object);
        entry.references.push_back(bool(arg.object));
        if (arg.object) {
            if (authority.Find(arg.object) || (host && !networking)) haveServer = true;
            if (replica.Find(arg.object)) haveClient = true;
        }
    }
    if (WireSize(entry.packet) > maxMessage ||
        !Fits(pending, WireSize(entry.packet), [](const auto& e) { return WireSize(e.packet); })) return false;
    if (haveServer && haveClient) return false;
    if (haveServer) entry.server = true;
    if (haveClient) entry.server = false;
    if (host && !networking) {
        for (auto& arg : args) authority.Mint(arg.object);
        if (!Resolve(entry, authority)) return false;
        if (route == Route::Client && target != localPeerId) return false;
        return Invoke(entry.packet, authority, PlayerInfo(localPeerId, false), route == Route::Server);
    }
    // Client-side host callbacks can target clients too. Send those through the host's own
    // authenticated connection so they use the same object conversion as a guest call
    entry.packet.operation = uint64_t(route);
    entry.packet.revision = target;
    if (entry.server) {
        if (!Resolve(entry, authority)) return false;
        entry.packet.sender = localPeerId;
        if (route == Route::Server) return Invoke(entry.packet, authority, PlayerInfo(localPeerId, true), true);
        return Fanout(entry.packet, target);
    }
    pending.push_back(std::move(entry));
    Flush(false);
    return true;
}

static int Room(Message& message) {
    if (message.overflowed || message.bit < 0 || message.maxBit <= message.bit) return 0;
    return (message.maxBit - message.bit) / 8 - 8;
}

static void Frame(Message& message, std::string_view bytes) {
    Multiplayer::WriteBits(&message, channelTag, 32, true);
    Multiplayer::WriteBits(&message, int(bytes.size()), 16, true);
    for (unsigned char byte : bytes) Multiplayer::WriteBits(&message, byte, 8, true);
}

static bool Frame(Message& message, std::string& bytes) {
    if (!message.buffer || message.bit < 0 || message.overflowed) return false;
    uint64_t bits = uint64_t(message.bufferSize) * 8;
    if (bits < uint64_t(message.bit) + 48) return false;
    int bit = message.bit, uncompressed = message.uncompressBit;
    if (uint32_t(Multiplayer::ReadBits(&message, 32, true)) != channelTag) {
        message.bit = bit;
        message.uncompressBit = uncompressed;
        return false;
    }
    auto size = uint16_t(Multiplayer::ReadBits(&message, 16, true));
    if (size > 2048 || bits < uint64_t(message.bit) + size * 8ull) return false;
    bytes.reserve(size);
    for (unsigned i = 0; i < size; ++i) bytes.push_back(char(Multiplayer::ReadBits(&message, 8, true)));
    return true;
}

static void ResetClient() {
    ++localRun;
    DiscardWaiters();
    replica = {};
    appeared.clear();
    retiredConnection = (std::max)(retiredConnection, connectionToken);
    edits.clear();
    unboundEdits.clear();
    std::erase_if(pending, [](auto& e) { return !e.server; });
    clientPlayers.clear();
    peerBindings = {};
    clientPipe = {};
    connectionToken = localPeerId = 0;
    clientWorld = 1;
    clientGeneration = 0;
    waiting.clear();
    incomingCalls.clear();
    applied.clear();
    requested.clear();
}

static void ResetServer() {
    ++localRun;
    links = {};
    authority = {};
    accepted.clear();
    serverPlayers.clear();
    std::erase_if(pending, [](auto& e) { return e.server; });
}

void ModNet::BeginRun(GameEngine& game) {
    NetworkLock lock;
    if ((activeClient && &game == &activeClient->gameEngine && networking) || (game.clientSide && networking)) {
        // Ask for replay on the same authenticated connection, before binding any replacement objects
        ++clientWorld;
        ++localRun;
        DiscardWaiters();
        clientPipe = {};
        waiting.clear();
        incomingCalls.clear();
        replica = {};
        appeared.clear();
        edits.clear();
        unboundEdits.clear();
        applied.clear();
        requested.clear();
        clientPlayers.clear();
        std::erase_if(pending, [](auto& e) { return !e.server; });
    } else ResetServer();
}

static void newGame(SafetyHookContext& ctx) {
    ModNet::BeginRun(*reinterpret_cast<GameEngine*>(ctx.ecx));
}

static void Sweep() {
    authority.Sweep();
    replica.Sweep();
    std::erase_if(appeared, [](auto& e) { return e.first.expired(); });
    std::erase_if(accepted, [](auto& entry) {
        return !authority.Find(entry.first.object) || (entry.first.player && !authority.Find(entry.first.player));
    });
    for (auto& link : links)
        {
            std::erase_if(link.sent, [](auto& entry) { return !accepted.contains(entry.first); });
            std::erase_if(link.processed, [](auto& entry) { return !accepted.contains(entry.first); });
        }
    std::erase_if(edits, [](auto& e) { return e.second.data.expired(); });
}

static void RefreshServer(Server& server) {
    serverPlayers.clear();
    for (size_t i = 0; i < links.size(); ++i) {
        auto conn = i < server.clientData.size() ? server.clientData[i] : nullptr;
        auto& link = links[i];
        if (!conn || !conn->active) {
            if (link.token) link = {};
            continue;
        }
        if (link.connection != conn || (!link.player.expired() && link.player.lock() != conn->player)) {
            link = {};
            link.token = NextId();
            link.peerId = NextId();
            link.connection = conn;
            link.player = conn->player;
        }
        link.player = conn->player;
        authority.Mint(conn->player);
        serverPlayers.push_back({link.peerId, conn->playerName, conn->player, unsigned(i), conn->steamIDUser.value});
        if (conn->isHost) localPeerId = link.peerId;
    }
}

void ModNet::WriteState(Server& server, unsigned slot, Snapshot& snapshot, Message& message) {
    if (!enabled || slot >= links.size() || Multiplayer::vanillaHost) return;
    NetworkLock lock;
    if (activeServer && activeServer != &server) ResetServer();
    activeServer = &server;
    serverThread = GetCurrentThreadId();
    RefreshServer(server);
    auto& link = links[slot];
    auto room = Room(message);
    if (!link.token || snapshot.numEntities < 0 || size_t(snapshot.numEntities) > snapshot.netEntities.size()) return;
    NativeObjects objects;
    for (int i = 0; i < snapshot.numEntities; ++i) {
        auto& state = snapshot.netEntities[i];
        auto entity = server.netEntities.find(state.number);
        if (entity != server.netEntities.end() && entity->second && entity->second->netId == state.number &&
            entity->second->type == state.type) AddObject(objects, entity->second);
    }
    for (auto& player : server.gameEngine.players)
        if (player) AddCarried(objects, player);
    std::set<uint64_t> replaced;
    link.present.clear();
    for (auto& [id, entry] : objects) {
        if (!entry.object) continue;
        auto& identity = link.nativeIds[id];
        auto token = authority.Mint(entry.object);
        if (identity.token != token) {
            if (identity.token) replaced.insert(identity.token);
            identity = {token, uint32_t(snapshot.messageNum)};
        }
        link.present.insert(token);
    }
    for (auto token : replaced) {
        if (link.present.contains(token)) continue;
        link.retiring.insert(token);
        link.replacements[link.generation++ % link.replacements.size()] = token;
    }
    if (room < 128) return;
    static uint64_t swept;
    auto now = GetTickCount64();
    if (now - swept > 2000) { Sweep(); swept = now; }
    Flush(true);
    for (auto it = link.retiring.begin(); it != link.retiring.end();) {
        Packet retired{Packet::Retire};
        retired.key.name = "retired";
        retired.key.object = *it;
        if (!link.pipe.Push(retired)) break;
        it = link.retiring.erase(it);
    }
    for (auto& [key, packet] : accepted) {
        if (!link.present.contains(key.object) || (key.player && !link.present.contains(key.player))) continue;
        auto found = link.sent.find(key);
        if (found != link.sent.end() && found->second == packet.revision) continue;
        auto outgoing = packet;
        if (link.hydrate.contains(key)) outgoing.kind = Packet::Hydrate;
        auto ack = link.processed.find(key);
        outgoing.operation = ack == link.processed.end() ? 0 : ack->second;
        if (!link.pipe.Push(outgoing)) break;
        link.sent[key] = packet.revision;
    }
    std::string out;
    Extra::Number(out, link.token);
    Extra::Number(out, link.world);
    Extra::Number(out, link.peerId);
    Extra::Number(out, uint32_t(snapshot.messageNum));
    Extra::Number(out, link.generation);
    for (auto token : link.replacements) Extra::Number(out, token);
    auto rosterAt = out.size();
    Extra::Number(out, uint8_t(0));
    for (size_t i = 0; i < serverPlayers.size() && i < 6 && int(out.size()) + 52 < room / 2; ++i) {
        const auto& peer = serverPlayers[link.rosterCursor++ % serverPlayers.size()];
        Extra::Number(out, uint8_t(peer.slot));
        Extra::Number(out, peer.id);
        Extra::Number(out, authority.Find(peer.player));
        Extra::Number(out, peer.steamId);
        ++out[rosterAt];
    }
    auto countAt = out.size();
    Extra::Number(out, uint8_t(0));
    uint8_t count = 0;
    // The native snapshot or the carrier's exact native item ID supplies the binding
    auto position = objects.lower_bound(int(link.cursor));
    for (size_t i = 0; i < objects.size() && count < 24 && int(out.size()) + 48 < room / 2; ++i) {
        if (position == objects.end()) position = objects.begin();
        auto& [id, entry] = *position++;
        link.cursor = id + 1;
        if (!entry.object) continue;
        auto& identity = link.nativeIds.at(id);
        Extra::Number(out, uint16_t(id));
        Extra::Number(out, uint16_t(entry.object->type));
        Extra::Number(out, identity.token);
        Extra::Number(out, identity.born);
        Extra::Number(out, entry.carrier ? authority.Find(entry.carrier) : uint64_t(0));
        ++count;
    }
    out[countAt] = char(count);
    auto available = (std::min)(chunkSize, size_t(room) - out.size() - 20);
    link.pipe.Write(out, available);
    Frame(message, std::string_view(out));
}

static void ClientList(Client& client) {
    clientPlayers.clear();
    std::array<std::shared_ptr<Player>, Multiplayer::playerSlots> players;
    for (auto& p : client.gameEngine.players)
        if (p && p->playerIndex < players.size()) players[p->playerIndex] = p;
    for (unsigned slot = 0; slot < players.size(); ++slot) {
        const auto* info = slot < client.playerInformation.size() ? &client.playerInformation[slot] : nullptr;
        const auto& player = players[slot];
        if (!player && (!info || !info->playerExists)) { peerBindings[slot] = {}; continue; }
        uint64_t steam = info ? info->steamId.value : 0;
        auto& binding = peerBindings[slot];
        if (steam && binding.steam && binding.steam != steam) binding = {};
        uint64_t id = networking ? binding.id : authority.Mint(player);
        if (networking && player && binding.object && replica.Find(player) != binding.object) id = 0;
        clientPlayers.push_back({id, info ? info->playerName : std::string{}, player, slot, steam});
        if (!networking && (!localPeerId || player == client.myPlayer)) localPeerId = id;
    }
}

static uint32_t lastSnapshot;
void ModNet::ReadState(Client& client, Message& message) {
    if (!enabled) return;
    NetworkLock lock;
    clientThread = GetCurrentThreadId();
    auto objects = Observe(client);
    std::string bytes;
    if (!Frame(message, bytes)) return;
    std::string_view in(bytes);
    uint64_t token, player;
    uint32_t snapshot, world, generation;
    std::array<uint64_t, 4> replacements;
    uint8_t count, peers;
    if (!Extra::Number(in, token) || !token || !Extra::Number(in, world) || !world || !Extra::Number(in, player) || !player ||
        !Extra::Number(in, snapshot) || !Extra::Number(in, generation) ||
        snapshot != client.netChan.incomingSequence || token <= retiredConnection) return;
    for (auto& replacement : replacements) if (!Extra::Number(in, replacement)) return;
    if (!Extra::Number(in, peers) || peers > 6 || in.size() < size_t(peers) * 25 + 21) return;
    auto roster = in.substr(0, size_t(peers) * 25);
    in.remove_prefix(roster.size());
    if (!Extra::Number(in, count) || count > 24 || in.size() < size_t(count) * 24 + 20) return;
    if (connectionToken && token != connectionToken) {
        if (token < connectionToken) return;
        ResetClient();
        objects = Observe(client);
    }
    if (connectionToken && int32_t(snapshot - lastSnapshot) <= 0) return;
    lastSnapshot = snapshot;
    if (!connectionToken) clientWorld = world;
    connectionToken = token;
    if (world != clientWorld) return;
    // Revoke bindings before delivering queued packets from this snapshot. The game can reuse
    // an ID while this client still holds its previous object. Missed revocations require fresh proofs
    uint32_t missed = generation - clientGeneration;
    if (missed > replacements.size()) replica = {};
    else for (uint32_t i = clientGeneration; i != generation; ++i) {
        auto old = replacements[i % replacements.size()];
        RetireAttachmentRequests(old);
        if (auto object = replica.Find(old)) replica.ids.erase(object);
        replica.objects.erase(old);
    }
    clientGeneration = generation;
    localPeerId = player;
    for (unsigned i = 0; i < peers; ++i) {
        uint8_t slot;
        PeerBinding binding;
        Extra::Number(roster, slot);
        Extra::Number(roster, binding.id);
        Extra::Number(roster, binding.object);
        Extra::Number(roster, binding.steam);
        if (slot < peerBindings.size()) peerBindings[slot] = binding;
    }
    for (unsigned i = 0; i < count; ++i) {
        uint16_t id, type;
        uint64_t incarnation;
        Extra::Number(in, id);
        Extra::Number(in, type);
        Extra::Number(in, incarnation);
        uint32_t born;
        Extra::Number(in, born);
        uint64_t carrier;
        Extra::Number(in, carrier);
        auto found = objects.find(id);
        if (found == objects.end() || !found->second.object) continue;
        const auto& entry = found->second;
        if (incarnation && entry.object->type == type && int32_t(appeared.at(entry.object) - born) >= 0 &&
            ((!carrier && !entry.carrier) || (carrier && entry.carrier && replica.Find(entry.carrier) == carrier)))
            replica.Bind(incarnation, entry.object);
    }
    ClientList(client);
    Flush(false);
    std::string complete;
    if (!clientPipe.Read(in, complete)) return;
    if (!complete.empty()) {
        Packet packet;
        if (Unpack(complete, packet)) {
            if (packet.kind == Packet::Accepted || packet.kind == Packet::Hydrate) ReceiveAccepted(packet);
            else if (packet.kind == Packet::Retire) {
                auto id = packet.key.object;
                RetireAttachmentRequests(id);
                if (auto object = replica.Find(id)) replica.ids.erase(object);
                replica.objects.erase(id);
                auto retired = [id](const auto& e) { return e.first.object == id || e.first.player == id; };
                std::erase_if(waiting, retired);
                std::erase_if(applied, retired);
                std::erase_if(edits, retired);
                std::erase_if(incomingCalls, [id](const Packet& call) {
                    return call.sender == id || std::ranges::any_of(call.args, [id](auto& arg) { return arg.first == id; });
                });
            } else if (packet.kind == Packet::Call && incomingCalls.size() < maxCalls && names.contains(packet.key.name) &&
                Fits(incomingCalls, WireSize(packet), WireSize)) incomingCalls.push_back(std::move(packet));
        }
    }
    std::erase_if(incomingCalls, [&](const Packet& call) {
        auto sender = PlayerInfo(call.sender, false);
        if (!sender.id) return false;
        for (auto& [id, arg] : call.args)
            if (id && !replica.Find(id)) return false;
        Invoke(call, replica, sender, false);
        return true;
    });
    decltype(waiting) retry;
    retry.swap(waiting);
    for (auto& [key, packet] : retry) ReceiveAccepted(packet);
}

static void clientInput(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaClient) return;
    auto& message = *reinterpret_cast<Message*>(ctx.ebp - 0x5C);
    auto& client = *reinterpret_cast<Client*>(ctx.edi);
    auto room = Room(message);
    NetworkLock lock;
    if (!connectionToken || client.netState != CLIENT_CONNECTED_AUTHENTICATED || room <= 32) return;
    Flush(false);
    std::string out;
    Extra::Number(out, connectionToken);
    Extra::Number(out, clientWorld);
    clientPipe.Write(out, (std::min)(chunkSize, size_t(room - 32)));
    Frame(message, std::string_view(out));
}

using ReceiveInput = void(__thiscall*)(Server*, CSteamID, int, Message*);
static ReceiveInput receiveInput;
static void __fastcall serverInput(Server* server, void*, CSteamID source, int slot, Message* message) {
    receiveInput(server, source, slot, message);
    if (Multiplayer::vanillaHost || slot < 0 || size_t(slot) >= links.size() || !message) return;
    std::string bytes;
    if (!Frame(*message, bytes)) return;
    std::string_view in(bytes);
    uint64_t token;
    uint32_t world;
    NetworkLock lock;
    auto& link = links[slot];
    if (size_t(slot) >= server->clientData.size() || !link.connection ||
        link.connection != server->clientData[slot] || !link.connection->active ||
        link.player.lock() != link.connection->player ||
        !Extra::Number(in, token) || !token || token != link.token || !Extra::Number(in, world)) return;
    if (world != link.world) {
        if (int32_t(world - link.world) <= 0) return;
        link.world = world;
        link.pipe = {};
        link.sent.clear();
        link.processed.clear();
        link.originated.clear();
        link.hydrate.clear();
    }
    auto sender = link.peerId;
    if (!sender) return;
    std::string complete;
    if (!link.pipe.Read(in, complete) || complete.empty()) return;
    Packet packet;
    if (!Unpack(complete, packet)) return;
    auto alive = [&](uint64_t id) {
        if (!link.present.contains(id)) return false;
        auto object = authority.Find(id);
        if (!object) return false;
        auto native = server->netEntities.find(object->netId);
        if (native != server->netEntities.end() && native->second == object) return true;
        if (object->type != TYPE_ITEM) return false;
        NativeObjects carried;
        for (auto& player : server->gameEngine.players) if (player) AddCarried(carried, player);
        auto item = carried.find(object->netId);
        return item != carried.end() && item->second.object == object;
    };
    if (packet.key.object && !alive(packet.key.object)) return;
    if (packet.key.player && !alive(packet.key.player)) return;
    for (auto& [id, bytes] : packet.args) if (id && !alive(id)) return;
    if (packet.kind == Packet::Create || packet.kind == Packet::Publish) {
        if (!packet.operation) return;
        auto key = packet.key;
        auto op = packet.operation;
        bool exists = accepted.contains(key);
        // A reconnecting guest can run a class callback before it receives the retained value
        bool needsReplay = exists && !packet.revision && !link.originated.contains(key);
        if (needsReplay || Accept(std::move(packet), sender, false)) {
            if (!exists) link.originated.insert(key);
            if (needsReplay) link.hydrate.insert(key);
            else link.hydrate.erase(key);
            link.processed[key] = op;
            link.sent.erase(key);
        }
    }
    else if (packet.kind == Packet::Call) {
        packet.sender = sender;
        if (packet.operation == uint64_t(Route::Server)) Invoke(packet, authority, PlayerInfo(sender, true), true);
        else if (packet.operation == uint64_t(Route::Client) && packet.revision)
            Fanout(packet, packet.revision);
        else if (packet.operation == uint64_t(Route::AllClients)) Fanout(packet, 0);
    }
}

static void step(Client* client, Input*) {
    NetworkLock lock;
    std::erase_if(requested, [](auto& e) { return e.first.expired(); });
    for (auto it = waiters.begin(); it != waiters.end();) {
        std::erase_if(it->second, [](WhenAttached& entry) {
            if (!entry.owner.expired() && (!entry.keyed || !entry.player.expired())) return false;
            NetworkLock::After([unused = std::move(entry.callback)] {});
            return true;
        });
        if (it->second.empty()) it = waiters.erase(it);
        else ++it;
    }
    bool connected = client->netState == CLIENT_CONNECTED_AUTHENTICATED;
    if ((activeClient && activeClient != client) || (!connected && clientAuthenticated)) {
        ResetClient();
        retiredConnection = 0;
        if (activeClient || activeServer != client->server) ResetServer();
    }
    activeClient = client;
    clientThread = GetCurrentThreadId();
    clientAuthenticated = connected;
    networking = connected || client->server;
    host = client->server || client->netState == CLIENT_DISCONNECTED || client->netState == CLIENT_HOSTING;
    ClientList(*client);
    if (!networking) serverPlayers = clientPlayers;
}

static void destroyClient(Client* client) {
    NetworkLock lock;
    if (activeClient != client) return;
    ResetClient();
    ResetServer();
    activeClient = nullptr;
    activeServer = nullptr;
    serverThread = clientThread = 0;
    networking = false;
    host = true;
}

void ModNet::Init() {
    static SafetyHookMid run = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C1570), newGame);
    static SafetyHookMid send = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15CCB4), clientInput);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36C7D0), serverInput, reinterpret_cast<void**>(&receiveInput));
    sdk::UI::OnStep.connect(step);
    sdk::UI::OnClientDestroyed.connect(destroyClient);
}
