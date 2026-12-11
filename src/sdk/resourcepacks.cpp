#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Vagante/resources.h>
#include <atomic>
#include <cstring>
#include <string_view>
#include <unordered_set>
#include "loader_settings.h"
#include "sdk_registry.h"

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static Logger packLogger("Resource packs");
static char* packPath = nullptr;
std::unordered_set<std::string> Loader::loadedPacks;
static std::atomic<uint64_t> gameplayPackHash = UINT64_MAX;
using LoadArchiveFn = void(__thiscall*)(ResourceArchive* archiveThis);
using DestroyArchiveFn = void*(__thiscall*)(ResourceArchive* archiveThis, uint flags);
static LoadArchiveFn LoadArchive;
static DestroyArchiveFn DestroyArchive;

std::optional<uint64_t> Loader::GetGameplayPackHash() {
    if (settings.packs.empty()) return 0;
    // A command-line join can reach the handshake while Vagante is still opening data.vra
    auto hash = gameplayPackHash.load();
    if (hash == UINT64_MAX) return std::nullopt;
    return hash;
}

void archivePathDetour(SafetyHookContext& ctx) {
    if (packPath) *reinterpret_cast<char**>(ctx.esp) = packPath;
}

void useResourcePacksDetour(SafetyHookContext& ctx) {
    if (!Loader::settings.packs.empty()) ctx.ecx = 1;
}

static void ApplyPackBlocks(ResourceArchive* archive, ResourceArchive* pack, std::unordered_set<std::string>& replaced) {
    for (auto& [name, block] : pack->memoryBlocks) {
        // Once a higher pack replaces this file, archive no longer has the copy from data.vra
        if (!block || replaced.contains(name)) continue;
        auto& original = archive->memoryBlocks[name];
        if (original && original->size == block->size) {
            if (block->size == 0 || std::memcmp(original->data, block->data, block->size) == 0)
                continue;
        }
        replaced.insert(name);
        std::swap(original, block);
    }
}

static void ApplyPackText(char*& original, char*& packData, bool& replaced) {
    if (replaced || !packData || !*packData) return;
    if (original && std::strcmp(original, packData) == 0) return;
    std::swap(original, packData);
    replaced = true;
}

static bool IsMediaBlock(const std::string& name) {
    auto dot = name.rfind('.');
    if (dot == name.npos) return false;
    for (auto ext : {".png", ".ttf", ".otf", ".frag", ".ogg", ".wav"})
        if (_stricmp(name.c_str() + dot, ext) == 0) return true;
    return false;
}

static uint64_t GameplayHash(ResourceArchive& archive, std::unordered_set<std::string>& replaced, bool rooms, bool attacks) {
    uint64_t hash = 14695981039346656037ull;
    bool changed = false;
    auto add = [&](std::string_view bytes) {
        changed = true;
        hash = (hash ^ bytes.size()) * 1099511628211ull;
        for (unsigned char byte : bytes) hash = (hash ^ byte) * 1099511628211ull;
    };
    if (rooms) {
        add("rooms");
        add(archive.roomData);
    }
    if (attacks) {
        add("attacks");
        add(archive.attackData);
    }
    // memoryBlocks is sorted, so equivalent packs can have different names and load orders
    for (auto& [name, block] : archive.memoryBlocks) {
        if (replaced.contains(name) && !IsMediaBlock(name)) {
            add("block");
            add(name);
            add(std::string_view(block->data, block->size));
        }
    }
    if (!changed) return 0;
    return hash == 0 || hash == UINT64_MAX ? 1 : hash;
}

void loadResourcePacksDetour(SafetyHookContext& ctx) {
    auto archive = reinterpret_cast<ResourceArchive*>(ctx.edi);
    if (ctx.ebx & 0xFF) return; // BL is set when generating a .vra
    if (!archive->loaded || Loader::settings.packs.empty()) {
        gameplayPackHash = 0;
        return;
    }
    std::unordered_set<std::string> replaced;
    bool replacedRooms = false, replacedPalettes = false, replacedAttacks = false;
    Loader::loadedPacks.clear();
    for (auto& path : Loader::settings.packs) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) {
            Loader::settingsError = "Resource pack not found: " + path;
            packLogger.LogError(Loader::settingsError);
            continue;
        }
        auto pack = new ResourceArchive{};
        packPath = path.data();
        LoadArchive(pack);
        packPath = nullptr;
        if (pack->loaded) {
            ApplyPackBlocks(archive, pack, replaced);
            ApplyPackText(archive->roomData, pack->roomData, replacedRooms);
            ApplyPackText(archive->paletteData, pack->paletteData, replacedPalettes);
            ApplyPackText(archive->attackData, pack->attackData, replacedAttacks);
            Loader::loadedPacks.insert(path);
            packLogger.Log("Loaded " + path);
        }
        else {
            Loader::settingsError = "Couldn't load resource pack: " + path;
            packLogger.LogError(Loader::settingsError);
        }
        // The replaced blocks went into pack, its destructor frees them
        DestroyArchive(pack, 1);
    }
    gameplayPackHash = GameplayHash(*archive, replaced, replacedRooms, replacedAttacks);
}

static void InitResourcePacks() {
    LoadArchive = reinterpret_cast<LoadArchiveFn>(moduleBaseAddress + 0x339180);
    DestroyArchive = reinterpret_cast<DestroyArchiveFn>(moduleBaseAddress + 0x33CE90);
    static SafetyHookMid pathHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3391D1), archivePathDetour);
    static SafetyHookMid usePacksHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x33C290), useResourcePacksDetour);
    // Merge before initialize queues textures, sounds and fonts
    static SafetyHookMid loadPacksHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x33C365), loadResourcePacksDetour);
}
SDK_REGISTER(InitResourcePacks);
