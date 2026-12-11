#include <Acolyte/background.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Acolyte/ui.h>
#include <resource_cache.h>
#include <Vagante/save.h>
#include <loadout.h>
#include <sdk_registry.h>
#include <save_selections.h>
#include <unordered_map>
#include <algorithm>
#include <array>
#undef LoadIcon

namespace fs = std::filesystem;

namespace sdk::Background {
    static std::unordered_map<std::string, ModdedBackground> ModdedBackgroundMap;
    static std::vector<std::string> ModdedBackgroundList;

    std::vector<std::string> GetRegisteredNames() {
        return ModdedBackgroundList;
    }
}

static Logger backgroundLogger("Acolyte");
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

using UpdateBackgroundTextFn = void(__thiscall*)(::Background* backgroundThis);
static UpdateBackgroundTextFn pOriginalUpdateBackgroundText = nullptr;
using UpdateClassBackgroundsFn = void(__thiscall*)(PlayerMenu* menuThis);
static UpdateClassBackgroundsFn pOriginalUpdateClassBackgrounds = nullptr;

void __fastcall updateBackgroundTextDetour(::Background* backgroundThis, void*) {
    auto moddedBackground = sdk::Background::GetByIndex(backgroundThis->type);
    if (!moddedBackground) {
        pOriginalUpdateBackgroundText(backgroundThis);
        return;
    }

    backgroundThis->name = (*moddedBackground)->name;
    backgroundThis->description = (*moddedBackground)->description;
    backgroundThis->positive = (*moddedBackground)->positive;
    backgroundThis->negative = (*moddedBackground)->negative;
}

void backgroundClassDetour(SafetyHookContext& ctx) {
    // Keep the class in EDX until getAvailableBackgrounds has filled the return vector
    ctx.edx = ctx.ebx;
}

void availableBackgroundsDetour(SafetyHookContext& ctx) {
    // Stats::getAvailableBackgrounds returns an empty vector for Random before reaching this
    auto& backgrounds = *reinterpret_cast<sdk::Background::BackgroundList*>(ctx.ebx);
    int classIndex = ctx.edx;
    bool unlockAll = *reinterpret_cast<bool*>(ctx.ebp + 8);
    for (auto& name : sdk::Background::ModdedBackgroundList) {
        auto& background = sdk::Background::ModdedBackgroundMap.at(name);
        bool shown = true;
        bool unlocked = unlockAll || background.unlocked;
        // The server asks for all backgrounds, don't use the host's unlocks for other players
        if (!unlockAll)
            background.OnCheckAvailability(classIndex, shown, unlocked);
        if (shown)
            backgrounds.push_back({static_cast<BackgroundType>(background.index), unlocked});
    }
    sdk::Background::OnGetAvailable(classIndex, backgrounds, unlockAll);
    std::array<bool, 256> seen{};
    std::erase_if(backgrounds, [&](auto entry) {
        auto id = static_cast<unsigned char>(entry.first);
        if (seen[id] || (id >= NUM_BACKGROUNDS && !sdk::Background::GetByIndex(id))) return true;
        seen[id] = true;
        return false;
    });
}

static int BackgroundRows(PlayerMenu* menu) {
    return static_cast<int>((menu->availableBackgrounds.size() + 4) / 5);
}

void __fastcall updateClassBackgroundsDetour(PlayerMenu* menuThis, void*) {
    pOriginalUpdateClassBackgrounds(menuThis);
    int selected = menuThis->selectedBackgroundIndex;
    auto& backgrounds = menuThis->availableBackgrounds;
    // updateClassBackgrounds keeps the old selection even if the background is now locked
    if (selected >= 0 && (static_cast<size_t>(selected) >= backgrounds.size() || !backgrounds[selected].second))
        menuThis->selectedBackgroundIndex = -1;

    int lastRow = (std::max)(6, BackgroundRows(menuThis) + 1);
    menuThis->customizeCursor.y = (std::min)(menuThis->customizeCursor.y, lastRow);
    menuThis->updateTextContainer = true;
}

void backgroundIconDetour(SafetyHookContext& ctx) {
    auto background = sdk::Background::GetByIndex(ctx.eax - 1);
    if (!background) return;

    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    if ((*background)->_iconLoaded)
        sdk::Resources::RefreshSpriteTexture(menu->backgroundIconsSprite, (*background)->iconFrame);
    ctx.eax = (*background)->iconFrame;
}

static int FirstBackgroundRow(PlayerMenu* menu) {
    if (menu->availableBackgrounds.size() <= 25) return 0;
    // The first two rows are the class and palette, the next five fit the background icons
    return (std::max)(0, menu->customizeCursor.y - 6);
}

void backgroundRowsDetour(SafetyHookContext& ctx) {
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    if (menu->availableBackgrounds.size() <= 25) return;
    int lastRow = BackgroundRows(menu) + 1;
    ctx.eip = moduleBaseAddress + (menu->customizeCursor.y < lastRow ? 0x31BE35 : 0x31BE4A);
}

void visibleBackgroundsDetour(SafetyHookContext& ctx) {
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    if (menu->availableBackgrounds.size() <= 25) return;
    int row = ctx.edi / 5;
    int firstRow = FirstBackgroundRow(menu);
    if (ctx.edi == 0) {
        // drawCustomizeMenu keeps the grid's position and render target in these locals
        float x = *reinterpret_cast<float*>(ctx.ebp - 0x260);
        float y = *reinterpret_cast<float*>(ctx.ebp - 0x264);
        auto target = *reinterpret_cast<sf::RenderTarget**>(ctx.ebp - 0x25C);
        sdk::UI::DrawScrollbar(target, {x + 128, y}, {12, 120}, firstRow, 5, BackgroundRows(menu));
    }
    if (row < firstRow || row >= firstRow + 5)
        ctx.eip = moduleBaseAddress + 0x3140B8;
}

void backgroundPositionDetour(SafetyHookContext& ctx) {
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    // drawCustomizeMenu stores the icon's row here before calculating its Y position
    *reinterpret_cast<int*>(ctx.ebp - 0x254) -= FirstBackgroundRow(menu);
}

void backgroundCursorDetour(SafetyHookContext& ctx) {
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    ctx.edx -= FirstBackgroundRow(menu);
}

void backgroundDetailsDetour(SafetyHookContext& ctx) {
    PlayerMenu* menu = reinterpret_cast<PlayerMenu*>(ctx.esi);
    // The description also checks if the cursor is in the first five background rows
    ctx.eax -= FirstBackgroundRow(menu);
}

void applyBackgroundDetour(SafetyHookContext& ctx) {
    std::shared_ptr<Player>& player = *reinterpret_cast<std::shared_ptr<Player>*>(ctx.ebp + 8);
    // A restored player keeps the items and skills from their save
    if (!*reinterpret_cast<bool*>(ctx.ebp + 0x20))
        ApplyStartingLoadout(*player);
    auto background = sdk::Background::GetByIndex(player->background.type);
    if (background)
        (*background)->OnApply(*player);
}

void saveBackgroundDetour(SafetyHookContext& ctx) {
    Player* player = reinterpret_cast<Player*>(ctx.esi);
    PlayerData* record = reinterpret_cast<PlayerData*>(ctx.ecx);
    // createSaveState only checks backgrounds 1..31, so custom ones would be saved as BG_NONE
    record->bg = player->background.type;
}

namespace sdk::Background {
    sigslot::signal<int, BackgroundList&, bool> OnGetAvailable;
    static std::vector<ModdedBackground*> assetLoadQueue;

    static void LoadQueuedAssets() {
        if (assetLoadQueue.empty() || !sdk::Resources::ResourcesInitialized) return;
        std::vector<ModdedBackground*> pending;
        pending.swap(assetLoadQueue);
        for (auto background : pending) background->LoadIcon();
    }

    ModdedBackground* ModdedBackground::LoadIcon() {
        if (_iconLoaded) return this;
        int frame = sdk::Resources::AppendTextureFrame("gui/character_menu/background_icons.png", (mod_path / "icon.png").string(), 24);
        if (frame >= 0) {
            iconFrame = frame;
            _iconLoaded = true;
        }
        return this;
    }

    ModdedBackground* ModdedBackground::LoadAssets() {
        assetLoadQueue.push_back(this);
        return this;
    }

    static std::optional<ModdedBackground*> RegisterInternal(fs::path backgroundPath, std::string displayName, bool loadAssets) {
        if (!fs::is_directory(backgroundPath)) {
            backgroundLogger.LogError("Background folder does not exist: " + backgroundPath.string());
            return std::nullopt;
        }

        if (ModdedBackgroundMap.contains(displayName)) {
            backgroundLogger.LogWarning("Background already registered: " + displayName);
            return &ModdedBackgroundMap.at(displayName);
        }

        // BackgroundType is a byte in players, saves and snapshots
        if (NUM_BACKGROUNDS + ModdedBackgroundList.size() > 255) {
            backgroundLogger.LogError("No background IDs left for: " + displayName);
            return std::nullopt;
        }

        auto& background = ModdedBackgroundMap[displayName];
        background.name = displayName;
        background.moddedindex = ModdedBackgroundList.size();
        background.index = NUM_BACKGROUNDS + background.moddedindex;
        SaveSelections::Register(SaveSelections::Background, background.index, displayName);
        background.mod_path = backgroundPath;
        ModdedBackgroundList.push_back(displayName);

        backgroundLogger.LogDebug("Registered background '" + displayName + "' at game index " + std::to_string(background.index));
        if (loadAssets)
            background.LoadAssets();
        return &background;
    }

    std::optional<ModdedBackground*> Register(std::string displayName, bool loadAssets) {
        return Register(displayName, displayName, loadAssets);
    }

    std::optional<ModdedBackground*> Register(std::string backgroundName, std::string displayName, bool loadAssets) {
        auto callingModulePath = Utils::GetCallingModule();
        if (!callingModulePath) {
            backgroundLogger.LogError("Failed to detect calling module for background: " + displayName);
            return std::nullopt;
        }
        fs::path modFolder = fs::path(*callingModulePath).parent_path();
        return RegisterInternal(modFolder / "backgrounds" / backgroundName, displayName, loadAssets);
    }

    std::optional<ModdedBackground*> RegisterFromPath(fs::path customPath, std::string displayName, bool loadAssets) {
        return RegisterInternal(customPath, displayName, loadAssets);
    }

    // Older mods import Register with a path under this name
    ACOLYTE_API std::optional<ModdedBackground*> Register(fs::path customPath, std::string displayName, bool loadAssets) {
        return RegisterFromPath(customPath, displayName, loadAssets);
    }

    std::optional<ModdedBackground*> GetByName(std::string displayName) {
        auto found = ModdedBackgroundMap.find(displayName);
        if (found != ModdedBackgroundMap.end())
            return &found->second;
        return std::nullopt;
    }

    std::optional<ModdedBackground*> GetByIndex(int gameIndex) {
        if (gameIndex < NUM_BACKGROUNDS) return std::nullopt;
        return GetByModdedIndex(gameIndex - NUM_BACKGROUNDS);
    }

    std::optional<ModdedBackground*> GetByModdedIndex(int moddedIndex) {
        if (moddedIndex >= 0 && (uint)moddedIndex < ModdedBackgroundList.size())
            return &ModdedBackgroundMap.at(ModdedBackgroundList[moddedIndex]);
        return std::nullopt;
    }

    bool IsModdedBackground(int gameIndex) {
        return gameIndex >= NUM_BACKGROUNDS;
    }

    void Refresh(PlayerMenu* menu) {
        updateClassBackgroundsDetour(menu, nullptr);
    }

    void InitBackground() {
        backgroundLogger.LogDebug("Initializing Background system...");
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0xF9890),
            &updateBackgroundTextDetour, reinterpret_cast<void**>(&pOriginalUpdateBackgroundText));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x31CE80),
            &updateClassBackgroundsDetour, reinterpret_cast<void**>(&pOriginalUpdateClassBackgrounds));
        static SafetyHookMid backgroundClassHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3BDE9F), backgroundClassDetour);
        static SafetyHookMid availableBackgroundsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3BDEDA), availableBackgroundsDetour);
        static SafetyHookMid backgroundIconHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x313D43), backgroundIconDetour);
        static SafetyHookMid applyBackgroundHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x309E23), applyBackgroundDetour);
        static SafetyHookMid saveBackgroundHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D0F34), saveBackgroundDetour);
        static SafetyHookMid backgroundRowsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x31BE30), backgroundRowsDetour);
        static SafetyHookMid visibleBackgroundsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x313D30), visibleBackgroundsDetour);
        static SafetyHookMid backgroundPositionHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x313EB4), backgroundPositionDetour);
        static SafetyHookMid backgroundCursorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3140E8), backgroundCursorDetour);
        static SafetyHookMid backgroundDetailsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3142AC), backgroundDetailsDetour);

        sdk::Resources::OnResourceInitialized.connect(LoadQueuedAssets);
        sdk::UI::OnStep.connect([](Client*, Input*) { LoadQueuedAssets(); });
        backgroundLogger.LogDebug("Background system initialized!");
    }

    SDK_REGISTER(InitBackground);
}
