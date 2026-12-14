#pragma once
#include <Vagante/net.h>
#include <atomic>
#include <string>

namespace Multiplayer {
    // Saves work in groups of four, so leave one spare slot for the 99 player limit
    constexpr unsigned playerSlots = 100;
    constexpr unsigned maxPlayers = 99;
    extern std::atomic<bool> vanillaHost;
    extern std::atomic<int> hostedMaxPlayers;
    extern bool vanillaClient;
    bool CanUseVanillaProtocol();
    const char* GetNetworkError();
    void ShowLobbyDialog(NetMenu& menu, std::string text);

    using WriteBitsFn = void(__thiscall*)(Message* messageThis, int value, int bits, bool uncompressed);
    using ReadBitsFn = int(__thiscall*)(Message* messageThis, int bits, bool uncompressed);
    extern WriteBitsFn WriteBits;
    extern ReadBitsFn ReadBits;

    inline bool HasBits(Message& message, unsigned bits) {
        return message.buffer && message.bit >= 0 && uint64_t(message.bit) + bits <= uint64_t(message.bufferSize) * 8;
    }

    inline bool ReadTag(Message& message, unsigned tag, unsigned headerBits) {
        if (!HasBits(message, headerBits)) return false;
        int bit = message.bit, uncompressed = message.uncompressBit;
        if (unsigned(ReadBits(&message, 32, true)) == tag) return true;
        // The next reader still needs the tag if this isn't our message
        message.bit = bit;
        message.uncompressBit = uncompressed;
        return false;
    }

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
