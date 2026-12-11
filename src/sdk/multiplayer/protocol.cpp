#include <Acolyte/utils.h>
#include <Acolyte/ui.h>
#include <Vagante/client.h>
#include <safetyhook.hpp>
#include "core.h"
#include "loader_settings.h"
#include "multiplayer.h"
#include <gameplay_patches.h>
#include "toml.hpp"
#include <algorithm>
#include <sstream>

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
// Vagante displays 1.10.1, but only sends 1.10 when joining a game
static std::string gameVersion = "1.10";
static std::string networkVersion = "1.10-acolyte-mp5";

class ISteamMatchmaking;
using NewGameFn = void(__thiscall*)(Client* clientThis, std::vector<PlayerClass> classes, std::vector<int> palettes);
using SteamMatchmakingFn = ISteamMatchmaking*(__cdecl*)();
using GetLobbyDataFn = const char*(__cdecl*)(ISteamMatchmaking* matchmaking, ulong64 lobby, const char* key);
using SetLobbyDataFn = bool(__cdecl*)(ISteamMatchmaking* matchmaking, ulong64 lobby, const char* key, const char* value);
using UpdateLobbyFn = void(__thiscall*)(Server* serverThis);
using LobbyJoinedFn = void(__thiscall*)(Client* clientThis, LobbyEnter_t* result, bool failed);
using DisconnectFn = void(__thiscall*)(Client* clientThis);

static NewGameFn NewGame = nullptr;
static SteamMatchmakingFn SteamMatchmaking = nullptr;
static GetLobbyDataFn GetLobbyData = nullptr;
static SetLobbyDataFn SetLobbyData = nullptr;
static DisconnectFn Disconnect = nullptr;
static GuiWindow* modDetailsPanel = nullptr;
static GuiLabel* modDetailsLabel = nullptr;

struct LobbyModStatus {
    std::string label;
    std::string details;
};

static std::string WriteLobbyMods() {
    toml::array mods;
    for (auto& mod : loadedMods)
        mods.push_back(toml::array{mod.name, mod.version});
    std::ostringstream text;
    text << toml::table{{"mods", std::move(mods)}};
    auto result = text.str();
    // Steam limits lobby data to 8192 bytes, a partial list could let the wrong mods join
    return result.size() < 8192 ? result : "unavailable = true";
}

static std::optional<std::vector<ModManifest>> ReadLobbyMods(std::string text) {
    if (text.empty() || text.size() >= 8192) return std::nullopt;
    try {
        auto data = toml::parse(text);
        auto mods = data["mods"].as_array();
        if (!mods) return std::nullopt;
        std::vector<ModManifest> result;
        std::unordered_set<std::string> names;
        for (auto& entry : *mods) {
            auto pair = entry.as_array();
            if (!pair || pair->size() != 2) return std::nullopt;
            auto name = pair->get(0)->value<std::string>();
            auto version = pair->get(1)->value<std::string>();
            if (!name || name->empty() || !version || !names.insert(*name).second)
                return std::nullopt;
            result.push_back({.name = std::move(*name), .version = std::move(*version)});
        }
        return result;
    }
    catch (toml::parse_error&) {
        return std::nullopt;
    }
}

static std::string ModText(std::string text) {
    for (auto& letter : text)
        if (static_cast<unsigned char>(letter) < 32) letter = ' ';
    return text;
}

static LobbyModStatus CompareLobbyMods(std::vector<ModManifest>& mods) {
    LobbyModStatus result;
    for (auto& mod : mods) {
        auto local = FindMod(loadedMods, mod.name);
        if (!local) {
            result.label = "Mods differ";
            result.details += "Missing: " + ModText(mod.name) + " " + ModText(mod.version) + "\n";
        }
        else if (local->version != mod.version) {
            if (result.label.empty()) result.label = "Mod versions differ";
            result.details += ModText(mod.name) + ": lobby " + ModText(mod.version) + ", yours " + ModText(local->version) + "\n";
        }
    }
    for (auto& mod : loadedMods) {
        if (!FindMod(mods, mod.name)) {
            result.label = "Mods differ";
            result.details += "Extra: " + ModText(mod.name) + " " + ModText(mod.version) + "\n";
        }
    }
    if (!result.label.empty()) return result;
    for (size_t i = 0; i < mods.size(); i++) {
        if (mods[i].name == loadedMods[i].name) continue;
        // Classes, backgrounds and affinities get their IDs when the mods register them
        result.label = "Mod order differs";
        result.details = "Load the mods in the same order as the host:\n";
        for (auto& mod : mods) result.details += ModText(mod.name) + "\n";
        break;
    }
    return result;
}

static LobbyModStatus GetLobbyModStatus(CSteamID lobby) {
    if (auto error = Multiplayer::GetNetworkError()) return {"Multiplayer unavailable", error};
    auto matchmaking = SteamMatchmaking ? SteamMatchmaking() : nullptr;
    if (!matchmaking || !GetLobbyData || !lobby.value)
        return {"Mod info unavailable", "Couldn't read this lobby's mod list."};
    std::string version = GetLobbyData(matchmaking, lobby.value, "gameversion");
    if (version != gameVersion && version != networkVersion)
        return {"Acolyte version differs", "This lobby uses a different Acolyte network version."};
    std::vector<ModManifest> mods;
    std::string gameplay = "0";
    if (version == networkVersion) {
        auto list = ReadLobbyMods(GetLobbyData(matchmaking, lobby.value, "acolyte_mods_v1"));
        if (!list)
            return {"Mod info unavailable", "This host hasn't provided a complete mod list."};
        mods = std::move(*list);
        gameplay = GetLobbyData(matchmaking, lobby.value, "acolyte_gameplay");
        if (gameplay.empty())
            return {"Pack info unavailable", "This host hasn't provided its resource pack information."};
    }
    auto result = CompareLobbyMods(mods);
    if (gameplay != std::to_string(*Loader::GetGameplayPackHash())) {
        if (result.label.empty()) result.label = "Resource packs differ";
        result.details += "Use the same gameplay data as the host. Cosmetic packs can differ.\n";
    }
    return result;
}

static void PublishLobbyMods(Server* server) {
    if (!server->steamIDLobby.value || !SteamMatchmaking || !SetLobbyData) return;
    auto matchmaking = SteamMatchmaking();
    if (!matchmaking) return;
    auto hash = Loader::GetGameplayPackHash();
    if (!hash) return;
    static std::string mods = WriteLobbyMods();
    SetLobbyData(matchmaking, server->steamIDLobby.value, "acolyte_mods_v1", mods.c_str());
    auto gameplay = std::to_string(*hash);
    SetLobbyData(matchmaking, server->steamIDLobby.value, "acolyte_gameplay", gameplay.c_str());
}

void lobbyModsCreatedDetour(SafetyHookContext& ctx) {
    PublishLobbyMods(reinterpret_cast<Server*>(ctx.ebx));
}

UpdateLobbyFn pOriginalUpdateLobby = nullptr;
void __fastcall updateLobbyModsDetour(Server* serverThis, void*) {
    pOriginalUpdateLobby(serverThis);
    if (serverThis->connectedToSteam) PublishLobbyMods(serverThis);
}

static std::string WrapModDetails(std::string text) {
    std::string result;
    std::istringstream lines(text);
    std::string line;
    int count = 0;
    while (std::getline(lines, line)) {
        do {
            if (count++ == 20) return result + "More differences...\n";
            size_t width = (std::min)(line.size(), size_t(60));
            if (width < line.size()) {
                auto space = line.rfind(' ', width);
                if (space != std::string::npos && space > 0) width = space;
                // Don't split a UTF-8 character between lines
                while (width > 0 && (static_cast<unsigned char>(line[width]) & 0xC0) == 0x80) width--;
            }
            result += line.substr(0, width) + "\n";
            line.erase(0, width);
            if (!line.empty() && line.front() == ' ') line.erase(0, 1);
        } while (!line.empty());
    }
    return result;
}

static std::string LobbyModDetails(LobbyModStatus& status) {
    if (status.label.empty()) return "";
    return WrapModDetails(status.label + "\nJoining disabled\n" + status.details);
}

static void DrawLobbyModDetails(Client* client, sf::RenderTarget* target) {
    auto menu = client->netMenu;
    if (!menu || !menu->open || menu->loading || menu->selectingCustomWorld || menu->animateInTimer) return;
    GuiServerDetails* selected = nullptr;
    for (auto row : menu->serverList) {
        if (row->hidden) continue;
        if (menu->mousePos.x >= row->x && menu->mousePos.x < row->x + row->w &&
            menu->mousePos.y >= row->y && menu->mousePos.y < row->y + row->h) {
            selected = row;
            break;
        }
    }
    if (!selected && menu->selectPos.x == 0 && menu->selectPos.y >= 0 && menu->selectPos.y < static_cast<int>(menu->serverList.size()))
        selected = menu->serverList[menu->selectPos.y];
    if (!selected || selected->hidden || selected->tooltip.empty()) return;
    if (!modDetailsPanel) {
        modDetailsPanel = sdk::UI::CreatePanel(10, 0, 377, 1);
        modDetailsLabel = sdk::UI::CreateLabel(16, 0, "");
        sdk::UI::AddElement(modDetailsPanel, modDetailsLabel);
    }
    if (modDetailsLabel->label != selected->tooltip) {
        auto& text = selected->tooltip;
        sdk::UI::SetText(modDetailsLabel, text);
        modDetailsPanel->h = 16 + 10 * std::count(text.begin(), text.end(), '\n');
    }
    modDetailsPanel->y = (std::min)(selected->y + selected->h + 4, static_cast<int>(menu->view.m_size.y) - modDetailsPanel->h - 8);
    modDetailsLabel->y = modDetailsPanel->y + 6;
    sdk::UI::Draw(modDetailsPanel, target, menu->view);
}

static void DestroyLobbyModDetails(Client*) {
    sdk::UI::Destroy(modDetailsPanel);
    modDetailsPanel = nullptr;
    modDetailsLabel = nullptr;
}

void lobbyModsResultDetour(SafetyHookContext& ctx) {
    // onLobbiesRetrieved has finished updating this row, including its joinable flag
    auto row = *reinterpret_cast<GuiServerDetails**>(ctx.ebp - 0xC8);
    auto status = GetLobbyModStatus(row->lobbySteamID);
    sdk::UI::SetTooltip(row, LobbyModDetails(status));
    if (!status.label.empty()) {
        row->joinable = false;
        row->doAction = false;
        row->joinButton->doAction = false;
        row->currentLevel = status.label;
    }
    row->disabled = !row->joinable;
    row->joinButton->disabled = !row->joinable;
}

LobbyJoinedFn pOriginalModLobbyJoined = nullptr;
void __fastcall modLobbyJoinedDetour(Client* clientThis, void*, LobbyEnter_t* result, bool failed) {
    if (!failed && result->m_EChatRoomEnterResponse == 1 && !clientThis->server && clientThis->netState == CLIENT_CONNECTING_LOBBY) {
        // Steam invites don't go through the browser, check again before connecting to the server
        auto status = GetLobbyModStatus(clientThis->steamIDLobby);
        if (!status.label.empty()) {
            Disconnect(clientThis);
            auto menu = clientThis->netMenu;
            menu->overlayDialogString = LobbyModDetails(status);
            menu->overlayDialogFrames = 300;
            return;
        }
    }
    pOriginalModLobbyJoined(clientThis, result, failed);
}

static std::string ConnectionVersion(uint64_t gameplay) {
    if (loadedMods.empty() && !gameplay) return networkVersion;
    uint64_t hash = 14695981039346656037ull;
    auto add = [&](std::string_view value) {
        for (unsigned char c : value) {
            hash ^= c;
            hash *= 1099511628211ull;
        }
        hash ^= 255;
        hash *= 1099511628211ull;
    };
    add(networkVersion);
    for (auto& mod : loadedMods) {
        add(mod.name);
        add(mod.version);
    }
    if (gameplay) add(std::to_string(gameplay));
    // Keep the hash short enough for the version field in the connect request
    std::string version = "mp5-";
    for (int i = 0; i < 11; ++i, hash >>= 6)
        version += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"[hash & 63];
    return version;
}

static void SetNetworkVersion(SafetyHookContext& ctx, bool server = false) {
    std::string_view version = server ? "host unavailable" : "client blocked";
    if (auto gameplay = Loader::GetGameplayPackHash(); gameplay && modLoadError.empty()) {
        static auto ready = ConnectionVersion(*gameplay);
        version = ready;
    }
    // ESP + 4 is the string data, ESP + 8 is its length
    *reinterpret_cast<const char**>(ctx.esp + 4) = version.data();
    *reinterpret_cast<uint*>(ctx.esp + 8) = version.size();
}

static bool CanBrowseVanillaLobbies() {
    return loadedMods.empty() && SteamMatchmaking && GetLobbyData;
}

static const char* GetLobbyVersion(CSteamID lobby) {
    if (!lobby.value) return "";
    auto matchmaking = SteamMatchmaking();
    return matchmaking ? GetLobbyData(matchmaking, lobby.value, "gameversion") : "";
}

void lobbyVersionDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaHost)
        ctx.eax = reinterpret_cast<uintptr_t>(networkVersion.data());
}

void lobbyVersionFilterDetour(SafetyHookContext& ctx) {
    if (CanBrowseVanillaLobbies()) {
        // Don't filter out vanilla lobbies here, checkLobbyVersionDetour checks each lobby's version
        ctx.eip = moduleBaseAddress + 0x2BB9E3;
        return;
    }
    ctx.edx = reinterpret_cast<uintptr_t>(networkVersion.data());
}

void checkLobbyVersionDetour(SafetyHookContext& ctx) {
    if (!CanBrowseVanillaLobbies()) return;
    CSteamID* lobby = reinterpret_cast<CSteamID*>(ctx.ebp - 0xA8); // GetLobbyByIndex writes the ID here
    auto version = GetLobbyVersion(*lobby);
    if (gameVersion != version && networkVersion != version)
        ctx.eip = moduleBaseAddress + 0x2BC170;
}

void serverVersionDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaHost) SetNetworkVersion(ctx, true);
}

void steamClientVersionDetour(SafetyHookContext& ctx) {
    Client* client = reinterpret_cast<Client*>(ctx.ebx);
    if (client->server)
        Multiplayer::vanillaClient = Multiplayer::vanillaHost.load();
    else if (client->connectAttempts == 1)
        Multiplayer::vanillaClient = Multiplayer::CanUseVanillaProtocol() && CanBrowseVanillaLobbies() && gameVersion == GetLobbyVersion(client->steamIDLobby);

    if (!Multiplayer::vanillaClient) SetNetworkVersion(ctx);
}

using IpConnectFn = void(__thiscall*)(Client*, sf::IpAddress, ushort);
static IpConnectFn pOriginalIpConnect = nullptr;

static void __fastcall beginIpConnectionDetour(Client* client, void*, sf::IpAddress address, ushort port) {
    if (auto error = Multiplayer::GetNetworkError()) {
        if (client->netState != CLIENT_DISCONNECTED) Disconnect(client);
        if (client->netMenu) {
            client->netMenu->loading = false;
            client->netMenu->overlayDialogString = error;
            client->netMenu->overlayDialogFrames = 300;
        }
        return;
    }
    // initiateServerConnectionUsingIp can fail before ipClientVersionDetour runs
    if (client->connectAttempts == 0)
        Multiplayer::vanillaClient = client->server && Multiplayer::vanillaHost.load();
    pOriginalIpConnect(client, address, port);
}

void ipClientVersionDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaClient) SetNetworkVersion(ctx);
}

void retryVanillaConnectionDetour(SafetyHookContext& ctx) {
    Client* client = reinterpret_cast<Client*>(ctx.edi);
    if (!Multiplayer::CanUseVanillaProtocol() || client->server) return;
    if (client->netState != CLIENT_CONNECTING_SERVER_IP && client->netState != CLIENT_CONNECTING_SERVER_STEAM) return;
    // IP joins don't have lobby data, check the server's version in SV_CONNECT_REJECT
    auto& reason = *reinterpret_cast<std::string*>(ctx.ebp - 0x428);
    static std::string mismatch = "Game version mismatch. Server version: " + gameVersion + " vs. Client: " + networkVersion;
    if (reason != mismatch) return;

    if (!Multiplayer::vanillaClient) {
        Multiplayer::vanillaClient = true;
        client->connectAttempts = 1;
        client->netLoadingFrames = 0;
        client->connectAttemptDelay = 0;
    }
    // Don't disconnect here, Client::processNetworkLogic will retry with the vanilla version
    ctx.eip = moduleBaseAddress + 0x15AF5A;
}

void sendPlayerListLoopDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaHost && ctx.ebx < Multiplayer::playerSlots * sizeof(ClientConnectionData*))
        ctx.eip = moduleBaseAddress + 0x365550;
}

static bool ReservedSeat(ClientConnectionData* connection) {
    return connection && connection->timedOut && connection->player;
}

static bool CanRequestSpectator(Server& server) {
    using sdk::detail::PatchPoint;
    if (Multiplayer::vanillaHost || !HasGameplayPatches(PatchPoint::LobbyAdmitPrefix, PatchPoint::LobbyAdmitPostfix)) return false;
    int occupied = 0;
    for (auto connection : server.clientData)
        if (connection && (connection->active || ReservedSeat(connection))) ++occupied;
    for (auto connection : server.pendingClientData)
        if (connection && connection->active) ++occupied;
    return occupied < Multiplayer::hostedMaxPlayers.load();
}

// IP and Steam check for returning players first, leave their seats alone
static void ipSpectatorDetour(SafetyHookContext& ctx) {
    if (!CanRequestSpectator(*reinterpret_cast<Server*>(ctx.edi))) return;
    ctx.esi = 0;
    ctx.eip = moduleBaseAddress + 0x36BC52;
}

static void steamSpectatorDetour(SafetyHookContext& ctx) {
    if (CanRequestSpectator(*reinterpret_cast<Server*>(ctx.ebx))) ctx.eip = moduleBaseAddress + 0x36B3DD;
}

static void keepReturningSeatDetour(SafetyHookContext& ctx) {
    auto server = reinterpret_cast<Server*>(ctx.ebx);
    if (Multiplayer::vanillaHost || server->gameEngine.playerCustomizeMenu.open) return;
    if (ReservedSeat(reinterpret_cast<ClientConnectionData*>(ctx.eax))) ctx.eip = moduleBaseAddress + 0x36C145;
}

using AuthenticateFn = void(__thiscall*)(Server*, bool, uint, bool);
static AuthenticateFn pOriginalAuthenticate = nullptr;

static void __fastcall admitDetour(Server* server, void*, bool authenticated, uint slot, bool reconnect) {
    using sdk::detail::PatchPoint;
    if (Multiplayer::GetNetworkError()) authenticated = false;
    if (!authenticated || !HasGameplayPatches(PatchPoint::LobbyAdmitPrefix, PatchPoint::LobbyAdmitPostfix))
        return pOriginalAuthenticate(server, authenticated, slot, reconnect);
    auto& connections = reconnect ? server->clientData : server->pendingClientData;
    if (slot >= connections.size() || !connections[slot] || !connections[slot]->active)
        return pOriginalAuthenticate(server, authenticated, slot, reconnect);
    auto connection = connections[slot];
    auto kind = sdk::AdmissionKind::NewPlayer;
    if (reconnect && connection->player)
        kind = sdk::AdmissionKind::ReturningPlayer;
    else if (!server->gameEngine.playerCustomizeMenu.open)
        kind = sdk::AdmissionKind::Spectator;
    bool vanillaAllowed = reconnect || kind != sdk::AdmissionKind::Spectator;
    sdk::PatchDecision decision;
    sdk::Admission admission{{*server, *connection, kind, vanillaAllowed}, decision};
    Dispatch(PatchPoint::LobbyAdmitPrefix, admission);
    bool admitted = decision.Allowed(vanillaAllowed);
    if (admitted) {
        pOriginalAuthenticate(server, authenticated, slot, reconnect);
        admitted = std::find(server->clientData.begin(), server->clientData.end(), connection) != server->clientData.end() && connection->active;
    }
    else {
        using Reject = void(__thiscall*)(Server*, CSteamID, sf::IpAddress, ushort, std::string);
        auto reason = decision.Result() == sdk::Vote::Default ? "That game has already started." : "A host mod declined this connection.";
        reinterpret_cast<Reject>(moduleBaseAddress + 0x36A440)(server, connection->steamIDUser,
            connection->remoteIp, connection->remoteUdpPort, reason);
        connection->active = false;
        if (reconnect) connection->timedOut = true;
    }
    sdk::AdmissionResult result{admission, decision.Result(), admitted};
    Dispatch(PatchPoint::LobbyAdmitPostfix, result);
}

void findPlayerSlotDetour(SafetyHookContext& ctx) {
    if (!Multiplayer::vanillaHost && ctx.ecx < Multiplayer::playerSlots)
        ctx.eip = moduleBaseAddress + 0x36C120;
}

void readPlayerListLoopDetour(SafetyHookContext& ctx) {
    if (ctx.esi >= Multiplayer::playerSlots * sizeof(PlayerInformation)) return;
    if (Multiplayer::vanillaClient && ctx.esi >= 4 * sizeof(PlayerInformation)) {
        // Vanilla sends 4 slots, use Client::onReceivePlayerList's empty slot branch to clear the rest
        Client* client = reinterpret_cast<Client*>(ctx.edi);
        ctx.eax = reinterpret_cast<uintptr_t>(client->playerInformation.data());
        ctx.eip = moduleBaseAddress + 0x14E725;
        return;
    }
    ctx.eip = moduleBaseAddress + 0x14E690;
}

// Item events and death/victory menus include empty slots too, vanilla only sends 4
void sendPlayerCountDetour(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaHost && ctx.eax > 4) ctx.eax = 4;
}

void readPlayerCountDetour(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaClient && ctx.eax > 4) ctx.eax = 4;
}

void finishJoinResetDetour(SafetyHookContext& ctx) {
    Client* client = reinterpret_cast<Client*>(ctx.ebx);
    if (!client->gameEngine.doNewGame) return;

    // onReceiveServerAuthenticationResponse sets doNewGame, but the level can arrive in the same frame
    // Run newGame first or Client::step will delete the level we just received
    auto& customizeMenu = client->gameEngine.playerCustomizeMenu;
    NewGame(client, customizeMenu.playerClasses, customizeMenu.playerPalettes);
}

void sendPaletteChoiceDetour(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaClient) return;

    // sendInputToServer sends the class, background and affinities, but not the palette
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.ebx);
    Message* message = reinterpret_cast<Message*>(ctx.ebp - 0x5C);
    Multiplayer::WriteBits(message, menu->playerPalette, 32, false);
}

void readPaletteChoiceDetour(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaHost) return;

    Message* message = *reinterpret_cast<Message**>(ctx.ebp + 0x14);
    int palette = Multiplayer::ReadBits(message, 32, false);
    if (palette < -1 || palette > 3)
        palette = -1; // addPlayer picks a random palette for -1

    Server* server = reinterpret_cast<Server*>(ctx.edi);
    uint slot = *reinterpret_cast<uint*>(ctx.ebp - 0x18);
    server->gameEngine.playerMenus[slot]->playerPalette = palette;
}

namespace Multiplayer {
    std::atomic<bool> vanillaHost = false;
    bool vanillaClient = false;
    WriteBitsFn WriteBits = nullptr;
    ReadBitsFn ReadBits = nullptr;

    bool CanUseVanillaProtocol() {
        return loadedMods.empty() && modLoadError.empty() && Loader::GetGameplayPackHash() == 0;
    }

    const char* GetNetworkError() {
        if (!modLoadError.empty()) return modLoadError.c_str();
        if (!Loader::GetGameplayPackHash()) return "Resource packs are still loading. Try joining or hosting again in a moment.";
        return nullptr;
    }

    void InitProtocol() {
        static SafetyHookMid ipSpectatorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36B8E1), ipSpectatorDetour);
        static SafetyHookMid steamSpectatorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36B28A), steamSpectatorDetour);
        static SafetyHookMid returningSeatHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36C153), keepReturningSeatDetour);
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36BEF0), admitDetour, reinterpret_cast<void**>(&pOriginalAuthenticate));
        NewGame = reinterpret_cast<NewGameFn>(moduleBaseAddress + 0x150190);
        WriteBits = reinterpret_cast<WriteBitsFn>(moduleBaseAddress + 0x2AF5E0);
        ReadBits = reinterpret_cast<ReadBitsFn>(moduleBaseAddress + 0x2AF840);
        Disconnect = reinterpret_cast<DisconnectFn>(moduleBaseAddress + 0x15DE80);

        auto steam = GetModuleHandleA("steam_api.dll");
        if (steam) {
            SteamMatchmaking = reinterpret_cast<SteamMatchmakingFn>(GetProcAddress(steam, "SteamAPI_SteamMatchmaking_v009"));
            GetLobbyData = reinterpret_cast<GetLobbyDataFn>(GetProcAddress(steam, "SteamAPI_ISteamMatchmaking_GetLobbyData"));
            SetLobbyData = reinterpret_cast<SetLobbyDataFn>(GetProcAddress(steam, "SteamAPI_ISteamMatchmaking_SetLobbyData"));
        }

        sdk::UI::OnDraw.connect(&DrawLobbyModDetails);
        sdk::UI::OnClientDestroyed.connect(&DestroyLobbyModDetails);
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36AAA0),
            &updateLobbyModsDetour, reinterpret_cast<void**>(&pOriginalUpdateLobby));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14CC50),
            &modLobbyJoinedDetour, reinterpret_cast<void**>(&pOriginalModLobbyJoined));
        static SafetyHookMid lobbyModsCreatedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36AF77), lobbyModsCreatedDetour);
        static SafetyHookMid lobbyModsResultHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2BC130), lobbyModsResultDetour);

        static SafetyHookMid lobbyVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36AEA9), lobbyVersionDetour);
        static SafetyHookMid lobbyVersionFilterHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2BB9D6), lobbyVersionFilterDetour);
        static SafetyHookMid lobbyResultHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2BBB9D), checkLobbyVersionDetour);

        static SafetyHookMid serverVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36377E), serverVersionDetour);
        static SafetyHookMid connectionVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3695DB), serverVersionDetour);
        static SafetyHookMid steamVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14D276), steamClientVersionDetour);
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14CAF0), beginIpConnectionDetour, reinterpret_cast<void**>(&pOriginalIpConnect));
        if (!pOriginalIpConnect || !pOriginalModLobbyJoined || !pOriginalAuthenticate) FailInitialization();
        static SafetyHookMid ipVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14C978), ipClientVersionDetour);
        static SafetyHookMid rejectVersionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15ACF6), retryVanillaConnectionDetour);

        static SafetyHookMid sendPlayerListHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36560B), sendPlayerListLoopDetour);
        static SafetyHookMid findPlayerSlotHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36C149), findPlayerSlotDetour);
        static SafetyHookMid readPlayerListHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14E7A8), readPlayerListLoopDetour);
        static SafetyHookMid sendVictoryMenusHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x366439), sendPlayerCountDetour);
        static SafetyHookMid sendDeathMenusHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x366567), sendPlayerCountDetour);
        static SafetyHookMid readVictoryMenusHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x158D51), readPlayerCountDetour);
        static SafetyHookMid readDeathMenusHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x158EDF), readPlayerCountDetour);
        static SafetyHookMid sendItemEventsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3677A2), sendPlayerCountDetour);
        static SafetyHookMid readItemEventsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1589E6), readPlayerCountDetour);
        static SafetyHookMid joinResetHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14DF2D), finishJoinResetDetour);
        static SafetyHookMid sendPaletteChoiceHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15C8C2), sendPaletteChoiceDetour);
        static SafetyHookMid readPaletteChoiceHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36CE12), readPaletteChoiceDetour);
    }
}
