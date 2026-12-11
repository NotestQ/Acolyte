#pragma once
#include <atomic>

struct Message;

namespace Multiplayer {
    // Saves work in groups of four, so leave one spare slot for the 99 player limit
    constexpr unsigned playerSlots = 100;
    constexpr unsigned maxPlayers = 99;
    extern std::atomic<bool> vanillaHost;
    extern std::atomic<int> hostedMaxPlayers;
    extern bool vanillaClient;
    bool CanUseVanillaProtocol();
    const char* GetNetworkError();

    using WriteBitsFn = void(__thiscall*)(Message* messageThis, int value, int bits, bool uncompressed);
    using ReadBitsFn = int(__thiscall*)(Message* messageThis, int bits, bool uncompressed);
    extern WriteBitsFn WriteBits;
    extern ReadBitsFn ReadBits;

    bool InitMultiplayer();
    void InitGameplay();
    bool InitPalettes();
    bool InitSaves();
    void InitStorage();
    void InitProtocol();
    void InitSessionData();
    bool ApplyPlayerLimits();
    void FailInitialization();
}
