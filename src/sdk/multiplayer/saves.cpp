#include <Acolyte/logger.h>
#include <Acolyte/utils.h>
#include <Acolyte/playerclass.h>
#include <Acolyte/ui.h>
#include <Vagante/client.h>
#include <safetyhook.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include "multiplayer.h"
#include <extra_storage.h>
#include <mod_net.h>
#include <loadout.h>
#include <save_selections.h>

namespace Extra = sdk::ExtraData::detail;

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static Logger saveLogger("Acolyte");

using SaveConstructorFn = GameSave*(__thiscall*)(GameSave* saveThis);
using SaveDestructorFn = void(__thiscall*)(GameSave* saveThis);
using CaptureSaveFn = void(__thiscall*)(GameSave* saveThis, GameEngine* engine);
using SaveFileFn = bool(__thiscall*)(GameSave* saveThis, std::string* filename);
using InitializeSaveFn = void(__thiscall*)(GameSave* saveThis, GameEngine* engine);
using DebugMessageFn = void(__thiscall*)(Client* client, std::string text);
static SaveConstructorFn SaveConstructor = nullptr;
static SaveDestructorFn SaveDestructor = nullptr;
static DebugMessageFn DebugMessage = reinterpret_cast<DebugMessageFn>(moduleBaseAddress + 0x154760);

// Each extra group of four players goes after the original save data
struct ExtraFooter {
    char magic[8];
    uint size;
};

struct SaveExtras {
    std::vector<std::shared_ptr<GameSave>> players;
    Extra::Records modData;
};
static SaveExtras capturedExtras;
static GameSave* capturedOwner = nullptr;
static unsigned captureOffset = 0;
static SaveExtras* restoringExtras = nullptr;
static std::map<std::string, SaveExtras> loadedExtras;
static std::mutex saveNoticeMutex;
static std::vector<std::string> saveNotices;

static void ShowSaveNotices(Client* client, Input*) {
    std::vector<std::string> notices;
    {
        std::lock_guard lock(saveNoticeMutex);
        notices.swap(saveNotices);
    }
    for (auto& text : notices) {
        DebugMessage(client, text);
        if (client->netMenu && client->netMenu->open) {
            client->netMenu->overlayDialogString = text;
            client->netMenu->overlayDialogFrames = 300;
        }
    }
}

static void DestroySave(GameSave* save) {
    SaveDestructor(save);
    ::operator delete(save);
}

static std::shared_ptr<GameSave> CreateSave() {
    // SaveConstructor initializes the vectors too, so don't construct GameSave twice
    GameSave* save = static_cast<GameSave*>(::operator new(sizeof(GameSave)));
    std::memset(save, 0, sizeof(GameSave));
    SaveConstructor(save);
    for (auto& player : save->m_playerData)
        player.playerClass = NUM_PLAYER_CLASSES;
    return std::shared_ptr<GameSave>(save, DestroySave);
}

void captureExtraSlotsDetour(SafetyHookContext& ctx) {
    // createSaveState reads four players, move ECX to the next group
    ctx.ecx += captureOffset * sizeof(std::shared_ptr<Player>);
}

CaptureSaveFn pOriginalCaptureSave = nullptr;
void __fastcall captureAllPlayersDetour(GameSave* saveThis, void*, GameEngine* engine) {
    pOriginalCaptureSave(saveThis, engine);
    capturedExtras.players.clear();
    capturedExtras.modData.clear();
    unsigned lastSlot = (std::min)(static_cast<unsigned>(engine->players.size()), Multiplayer::playerSlots);
    // Only trim empty slots at the end so players keep their indices
    while (lastSlot > 4 && !engine->players[lastSlot - 1])
        --lastSlot;

    for (captureOffset = 4; captureOffset < lastSlot; captureOffset += 4) {
        auto extra = CreateSave();
        pOriginalCaptureSave(extra.get(), engine);
        capturedExtras.players.push_back(std::move(extra));
    }
    captureOffset = 0;
    capturedOwner = nullptr;
    try {
        for (unsigned i = 0; i < lastSlot; ++i) {
            if (!engine->players[i]) continue;
            auto data = Extra::WriteSavedPlayer(*engine->players[i], engine->players);
            if (!data.empty()) capturedExtras.modData.emplace(std::to_string(i), std::move(data));
        }
    } catch (const std::exception& error) {
        std::string notice = std::string("Could not save mod data: ") + error.what();
        saveLogger.LogError(notice);
        std::lock_guard lock(saveNoticeMutex);
        saveNotices.push_back(std::move(notice));
        return;
    }
    if (SaveSelections::Write(*saveThis, capturedExtras.players, capturedExtras.modData))
        capturedOwner = saveThis;
    else
        saveLogger.LogError("Couldn't save an unregistered class, background or affinity.");
}

SaveFileFn pOriginalSaveFile = nullptr;
static bool WriteExtraPlayers(std::string& mainFile, std::string& extraFile) {
    std::ofstream output(mainFile, std::ios::binary | std::ios::app);
    uint32_t count = static_cast<uint32_t>(capturedExtras.players.size());
    output.write(reinterpret_cast<char*>(&count), sizeof(count));
    uint64_t total = sizeof(count);
    for (auto& extra : capturedExtras.players) {
        if (!pOriginalSaveFile(extra.get(), &extraFile)) return false;
        std::ifstream input(extraFile, std::ios::binary | std::ios::ate);
        auto length = input.tellg();
        if (length <= 0 || static_cast<uint64_t>(length) + total + 4 > UINT32_MAX) return false;
        uint32_t size = static_cast<uint32_t>(length);
        total += sizeof(size) + size;
        output.write(reinterpret_cast<char*>(&size), sizeof(size));
        input.seekg(0);
        output << input.rdbuf();
        if (!input || !output) return false;
    }
    ExtraFooter footer{{'V', 'M', 'E', 'P', 'S', 'A', 'V', 'E'}, static_cast<uint>(total)};
    output.write(reinterpret_cast<char*>(&footer), sizeof(footer));
    output.close();
    return output.good();
}

bool __fastcall saveAllPlayersDetour(GameSave* saveThis, void*, std::string* filename) {
    if (saveThis != capturedOwner) {
        saveLogger.LogError("Save has no captured extra-player records.");
        return false;
    }

    std::string destination = *filename;
    // The save menu reads every file in gamesaves, keep temporary ones in a subfolder
    auto directory = (std::filesystem::path(destination).parent_path() / ".acolyte").string();
    auto mainFile = Utils::CreateTemporaryFile(directory);
    if (!mainFile) return false;
    std::string extraFile = *mainFile + ".players-extra";
    bool saved = pOriginalSaveFile(saveThis, &*mainFile);
    saveThis->m_loadedFileName = destination;
    if (saved && !capturedExtras.players.empty())
        saved = WriteExtraPlayers(*mainFile, extraFile);
    if (saved && !capturedExtras.modData.empty()) {
        auto data = Extra::Pack(capturedExtras.modData);
        ExtraFooter footer{{'A', 'C', 'O', 'L', 'D', 'A', 'T', '1'}, static_cast<uint>(data.size())};
        std::ofstream output(*mainFile, std::ios::binary | std::ios::app);
        output.write(data.data(), data.size());
        output.write(reinterpret_cast<char*>(&footer), sizeof(footer));
        output.close();
        saved = output.good();
    }
    // Delete extraFile before moving mainFile, otherwise we could delete another instance's file if it gets the same name
    DeleteFileA(extraFile.c_str());
    if (!saved || !MoveFileExA(mainFile->c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(mainFile->c_str());
        return false;
    }
    if (capturedExtras.players.empty() && capturedExtras.modData.empty())
        loadedExtras.erase(destination);
    else
        loadedExtras[destination] = capturedExtras;
    return true;
}

SaveFileFn pOriginalLoadFile = nullptr;
static bool ReadSaveExtras(std::string& filename, std::string& extractedFile, SaveExtras& extras) {
    std::ifstream input(filename, std::ios::binary | std::ios::ate);
    if (!input) return false;
    auto length = input.tellg();
    if (length < static_cast<std::streamoff>(sizeof(ExtraFooter))) return true;
    ExtraFooter footer{};
    input.seekg(-static_cast<std::streamoff>(sizeof(footer)), std::ios::end);
    input.read(reinterpret_cast<char*>(&footer), sizeof(footer));
    if (!input) return false;
    // Mod data comes last, the extra player groups have their own footer before it
    if (std::memcmp(footer.magic, "ACOLDAT1", 8) == 0) {
        if (footer.size > static_cast<uint64_t>(length) - sizeof(footer)) return false;
        length -= static_cast<std::streamoff>(sizeof(footer)) + footer.size;
        input.seekg(length);
        std::string bytes(footer.size, '\0');
        if (!input.read(bytes.data(), bytes.size()) || !Extra::Unpack(bytes, extras.modData)) return false;
        if (length < static_cast<std::streamoff>(sizeof(footer))) return true;
        input.seekg(length - static_cast<std::streamoff>(sizeof(footer)));
        if (!input.read(reinterpret_cast<char*>(&footer), sizeof(footer))) return false;
    }
    bool legacy = std::memcmp(footer.magic, "VME8SAVE", 8) == 0;
    if (!legacy && std::memcmp(footer.magic, "VMEPSAVE", 8) != 0) return true;
    if (!footer.size || footer.size > static_cast<uint64_t>(length) - sizeof(footer)) return false;
    input.seekg(length - static_cast<std::streamoff>(sizeof(footer)) - static_cast<std::streamoff>(footer.size));
    uint32_t remaining = footer.size;
    uint32_t count = 1;
    if (!legacy) {
        if (remaining < sizeof(count)) return false;
        input.read(reinterpret_cast<char*>(&count), sizeof(count));
        remaining -= sizeof(count);
    }
    if (!count || count > Multiplayer::playerSlots / 4 - 1) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t size = remaining;
        if (!legacy) {
            if (remaining < sizeof(size)) return false;
            input.read(reinterpret_cast<char*>(&size), sizeof(size));
            remaining -= sizeof(size);
        }
        if (!input || !size || size > remaining) return false;
        std::vector<char> bytes(size);
        input.read(bytes.data(), bytes.size());
        if (!input) return false;
        remaining -= size;
        std::ofstream output(extractedFile, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), bytes.size());
        output.close();
        if (!output) return false;
        auto extra = CreateSave();
        if (!pOriginalLoadFile(extra.get(), &extractedFile)) return false;
        extras.players.push_back(std::move(extra));
    }
    return remaining == 0;
}

bool __fastcall loadAllPlayersDetour(GameSave* saveThis, void*, std::string* filename) {
    std::string source = *filename;
    auto directory = (std::filesystem::path(source).parent_path() / ".acolyte").string();
    auto mainFile = Utils::CreateTemporaryFile(directory);
    if (!mainFile) return false;
    std::string extractedFile = *mainFile + ".players-reading";

    // Read both parts from the same copy in case another instance saves over the original
    bool loaded = CopyFileA(source.c_str(), mainFile->c_str(), FALSE);
    if (loaded)
        loaded = pOriginalLoadFile(saveThis, &*mainFile);
    SaveExtras extras;
    std::string selectionError;
    if (loaded) {
        saveThis->m_loadedFileName = source;
        loaded = ReadSaveExtras(*mainFile, extractedFile, extras) &&
            SaveSelections::Read(*saveThis, extras.players, extras.modData, selectionError);
    }
    DeleteFileA(extractedFile.c_str());
    DeleteFileA(mainFile->c_str());
    if (!loaded) {
        if (selectionError.empty())
            saveLogger.LogError("Could not load players from " + source);
        else {
            auto notice = std::filesystem::path(source).filename().string() + ": " + selectionError;
            saveLogger.LogError(notice);
            std::lock_guard lock(saveNoticeMutex);
            if (std::find(saveNotices.begin(), saveNotices.end(), notice) == saveNotices.end())
                saveNotices.push_back(std::move(notice));
        }
        loadedExtras.erase(source);
        return false;
    }
    if (extras.players.empty() && extras.modData.empty())
        loadedExtras.erase(source);
    else
        loadedExtras[source] = std::move(extras);
    return true;
}

void checkLobbySaveDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaClient || !static_cast<uchar>(ctx.eax)) return;
    Client* client = *reinterpret_cast<Client**>(ctx.ebp - 0x8C);
    if (!client->gameEngine.networked) return;

    // Hide saves with mod data or extra players in a vanilla lobby
    // Client::loadGameSaveData checks AL before adding the save to the list
    auto& save = client->gameSave;
    for (auto& player : save.m_playerData) {
        if (player.playerClass == NUM_PLAYER_CLASSES) continue;
        if (player.playerClass > NUM_PLAYER_CLASSES || player.bg >= NUM_BACKGROUNDS) {
            ctx.eax = 0;
            return;
        }
        for (auto& affinity : player.affinities) {
            if (affinity.affinityType >= NUM_AFFINITY_TYPES) {
                ctx.eax = 0;
                return;
            }
        }
    }
    if (loadedExtras.contains(save.m_loadedFileName)) ctx.eax = 0;
}

InitializeSaveFn pOriginalInitializeSave = nullptr;
void __fastcall initializeAllPlayersDetour(GameSave* saveThis, void*, GameEngine* engine) {
    // The load menu copies GameSave, use the filename to find the extra players
    auto found = loadedExtras.find(saveThis->m_loadedFileName);
    auto previousExtras = restoringExtras;
    restoringExtras = found == loadedExtras.end() ? nullptr : &found->second;
    bool wasRestoring = restoringLoadout;
    restoringLoadout = true;
    ModNet::BeginRun(*engine);
    pOriginalInitializeSave(saveThis, engine);
    restoringLoadout = wasRestoring;
    restoringExtras = previousExtras;
    found = loadedExtras.find(saveThis->m_loadedFileName);
    if (found == loadedExtras.end() || found->second.modData.empty()) return;
    auto& data = found->second.modData;
    for (size_t i = 0; i < engine->players.size(); ++i) {
        auto slot = data.find(std::to_string(i));
        if (slot != data.end() && engine->players[i])
            Extra::ReadSavedPlayer(*engine->players[i], slot->second, engine->players);
    }
}

static PlayerData* ExtraRecord(unsigned slot) {
    unsigned group = slot / 4 - 1;
    if (!restoringExtras || group >= restoringExtras->players.size()) return nullptr;
    auto save = restoringExtras->players[group].get();
    return &save->m_playerData[slot % 4];
}

void restoreExtraPlayerDetour(SafetyHookContext& ctx) {
    unsigned slot = ctx.ebx / sizeof(std::shared_ptr<Player>);
    auto save = *reinterpret_cast<GameSave**>(ctx.ebp - 0x44);
    auto record = slot < 4 ? &save->m_playerData[slot] : ExtraRecord(slot);
    if (!record) {
        // Let the game clear this player's slot and menu
        ctx.eip = moduleBaseAddress + 0x1D21B6;
        return;
    }
    ctx.esi = reinterpret_cast<uintptr_t>(&record->bg);
    *reinterpret_cast<uintptr_t*>(ctx.ebp - 0x3C) = ctx.esi;
    // Modded classes start above NUM_PLAYER_CLASSES, check the registered classes too
    bool available = (record->playerClass >= CLASS_KNIGHT && record->playerClass < NUM_PLAYER_CLASSES) ||
        sdk::PlayerClass::GetByIndex(record->playerClass).has_value();
    ctx.eip = moduleBaseAddress + (available ? 0x1D2219 : 0x1D21B6);
}

void restoreExtraInventoryDetour(SafetyHookContext& ctx) {
    unsigned slot = ctx.ebx / sizeof(std::shared_ptr<Player>);
    if (slot < 4) return;
    ctx.eax = reinterpret_cast<uintptr_t>(ExtraRecord(slot));
    *reinterpret_cast<uintptr_t*>(ctx.ebp - 0x44) = ctx.eax;
}

namespace Multiplayer {
    bool InitSaves() {
        sdk::UI::OnStep.connect(&ShowSaveNotices);
        SaveConstructor = reinterpret_cast<SaveConstructorFn>(moduleBaseAddress + 0x14A880);
        SaveDestructor = reinterpret_cast<SaveDestructorFn>(moduleBaseAddress + 0x14AB20);

        static SafetyHookMid lobbySaveHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x16957F), checkLobbySaveDetour);
        static SafetyHookMid captureSlotsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D0284), captureExtraSlotsDetour);
        static SafetyHookMid restorePlayerHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D21B0), restoreExtraPlayerDetour);
        static SafetyHookMid restoreInventoryHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D23F7), restoreExtraInventoryDetour);

        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D0180),
            &captureAllPlayersDetour, reinterpret_cast<void**>(&pOriginalCaptureSave));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D4A80),
            &saveAllPlayersDetour, reinterpret_cast<void**>(&pOriginalSaveFile));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D3400),
            &loadAllPlayersDetour, reinterpret_cast<void**>(&pOriginalLoadFile));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D1A10),
            &initializeAllPlayersDetour, reinterpret_cast<void**>(&pOriginalInitializeSave));
        return pOriginalCaptureSave && pOriginalSaveFile && pOriginalLoadFile && pOriginalInitializeSave;
    }
}
