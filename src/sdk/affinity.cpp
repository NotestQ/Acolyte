#include <Acolyte/affinity.h>
#include <Acolyte/playerclass.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Acolyte/ui.h>
#include <resource_cache.h>
#include <content_registry.h>
#include <sdk_registry.h>
#include <save_selections.h>
#include <unordered_map>
#include <algorithm>
#include <game_memory.h>
#include <gameplay_patches.h>
#include <loadout.h>
#include <random_pool.h>
#include <cmath>
#include <array>
#undef LoadIcon

namespace fs = std::filesystem;

namespace sdk::Affinity {
    static ContentRegistry<ModdedAffinity> affinities;

    std::vector<std::string> GetRegisteredNames() {
        return affinities.Names();
    }
}

static Logger affinityLogger("Acolyte");
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

using AffinityConstructorFn = ::Affinity*(__thiscall*)(::Affinity* affinityThis, AffinityType type, uint levels);
using GetNewAffinityFn = ::Affinity*(__fastcall*)(AffinityType type, int stat);
using SetStartingAffinitiesFn = void(__cdecl*)(std::shared_ptr<Player> player);
using PopulateAffinitiesFn = void(__cdecl*)(std::shared_ptr<Player> player, std::vector<AffinityType> affinities);
using SetSpriteFrameFn = void(__thiscall*)(Sprite* spriteThis, int frame);

static AffinityConstructorFn AffinityConstructor = nullptr;
static PopulateAffinitiesFn PopulateAffinities = nullptr;
static SetSpriteFrameFn SetSpriteFrame = nullptr;
static AffinityVTable customAffinityVTable;
static std::unordered_map<int, std::vector<AffinityType>> classAffinities;
static std::unordered_map<int, std::array<bool, NUM_PLAYER_STATS>> classStatTrees;

void __fastcall initCustomAffinity(::Affinity* affinityThis, void*) {
    auto modded = sdk::Affinity::GetByIndex(affinityThis->affinityType);
    if (!modded) return;
    affinityThis->name = (*modded)->name;
    affinityThis->skillNames.clear();
    affinityThis->skillDescriptions.clear();
    for (auto& skill : (*modded)->skills) {
        affinityThis->skillNames.push_back(skill.name);
        affinityThis->skillDescriptions.push_back(skill.description);
    }
}

void __fastcall levelUpCustomAffinity(::Affinity* affinityThis, void*, AffinityAttributes*) {
    affinityThis->level++;
}

GetNewAffinityFn pOriginalGetNewAffinity = nullptr;
::Affinity* __fastcall getNewAffinityDetour(AffinityType type, int stat) {
    auto modded = sdk::Affinity::GetByIndex(type);
    if (!modded) return pOriginalGetNewAffinity(type, stat);

    uint levels = (std::max)(1u, static_cast<uint>((*modded)->skills.size()));
    auto affinity = ConstructGameObject<::Affinity>(moduleBaseAddress, AffinityConstructor, type, levels);
    affinity->vtable = &customAffinityVTable;
    affinity->stat = 0;
    return affinity;
}

SetStartingAffinitiesFn pOriginalSetStartingAffinities = nullptr;
void __cdecl setClassAffinitiesDetour(std::shared_ptr<Player> player) {
    auto found = classAffinities.find(player->playerClass);
    if (found == classAffinities.end()) {
        pOriginalSetStartingAffinities(player);
        return;
    }
    PopulateAffinities(player, found->second);
}

void ApplyStartingStatTrees(Player& player) {
    auto found = classStatTrees.find(player.playerClass);
    if (found == classStatTrees.end()) return;
    auto missing = found->second;
    std::erase_if(player.affinities, [&](::Affinity* tree) {
        if (tree->affinityType != STATS) return false;
        if (tree->stat >= 0 && tree->stat < NUM_PLAYER_STATS && missing[tree->stat]) {
            missing[tree->stat] = false;
            return false;
        }
        tree->vtable->destroy(tree, 1);
        return true;
    });
    // Skeleton starts with no trees, even if the mod asked for one
    for (int stat = 0; stat < NUM_PLAYER_STATS; ++stat) {
        if (!missing[stat]) continue;
        auto tree = pOriginalGetNewAffinity(STATS, stat);
        tree->vtable->initSkillStrings(tree);
        player.affinities.push_back(tree);
    }
}

static void cycleAffinityTabDetour(SafetyHookContext& ctx) {
    if (ctx.eax != STATE_AFFINITIES) return;
    auto menu = reinterpret_cast<PlayerMenu*>(ctx.edx);
    if (menu->player->affinities.empty())
        ctx.eax = menu->state == STATE_STATS ? STATE_INVENTORY : STATE_STATS;
}

static void CheckAffinitySelection(PlayerMenu* menu) {
    if (menu->state != STATE_AFFINITIES) return;
    // setPlayer keeps the old tab and cursor, even if the new player has no trees
    if (!menu->player || menu->player->affinities.empty()) {
        menu->state = STATE_INVENTORY;
        menu->currAffinity = {};
    } else if (static_cast<size_t>(menu->currAffinity.y) >= menu->player->affinities.size()) {
        menu->currAffinity = {};
    }
}

static void ApplySkill(Player* player, ::Affinity* affinity) {
    auto modded = sdk::Affinity::GetByIndex(affinity->affinityType);
    if (modded && affinity->level > 0 && affinity->level <= (*modded)->skills.size())
        (*modded)->skills[affinity->level - 1].OnApply(*player);
}

void applyAffinitySkillDetour(SafetyHookContext& ctx) {
    // levelUpAffinity has incremented the level, updateStats runs next
    ApplySkill(reinterpret_cast<Player*>(ctx.esi), reinterpret_cast<::Affinity*>(ctx.edi));
}

void reconnectAffinitySkillDetour(SafetyHookContext& ctx) {
    // setReconnectData calls the affinity directly instead of Player::levelUpAffinity
    ApplySkill(reinterpret_cast<Player*>(ctx.edi), reinterpret_cast<::Affinity*>(ctx.esi));
}

void reconnectAffinityLimitDetour(SafetyHookContext& ctx) {
    auto* affinity = reinterpret_cast<::Affinity*>(ctx.esi);
    if (!sdk::Affinity::GetByIndex(affinity->affinityType)) return;
    // setReconnectData only restores the first ten levels
    ctx.eip += ctx.ebx < affinity->maxLevel ? 0x9 : 0xD5;
}

void affinityIconDetour(SafetyHookContext& ctx) {
    auto* affinity = reinterpret_cast<::Affinity*>(ctx.ecx);
    auto modded = sdk::Affinity::GetByIndex(affinity->affinityType);
    if (!modded || !(*modded)->_iconLoaded) return;
    sdk::Resources::RefreshSpriteTexture(affinity->iconSprite, (*modded)->iconFrame);
    SetSpriteFrame(&affinity->iconSprite, (*modded)->iconFrame);
}

void singleAffinityLevelDetour(SafetyHookContext& ctx) {
    // drawAffinitiesMenu divides the connector spacing by maxLevel - 1
    if (ctx.eax == 0) ctx.eax = 1;
}

static bool IsRegisteredAffinity(AffinityType type) {
    return (type >= 0 && type < NUM_AFFINITY_TYPES) || sdk::Affinity::GetByIndex(type);
}

static void RollAffinities(std::vector<AffinityType>& affinities, std::vector<AffinityType>& result) {
    using sdk::detail::PatchPoint;
    std::vector<sdk::WeightedAffinity> candidates;
    for (auto type : affinities) candidates.push_back({type, 1});
    int count = 4;
    sdk::AffinityPool pool{candidates, count};
    Dispatch(PatchPoint::AffinityRollPrefix, pool);
    std::erase_if(candidates, [](auto entry) {
        return !IsRegisteredAffinity(entry.type) || entry.weight <= 0 || !std::isfinite(entry.weight);
    });

    while (int(result.size()) < count && !candidates.empty()) {
        auto type = candidates[PickWeighted(candidates)].type;
        result.push_back(type);
        std::erase_if(candidates, [&](auto entry) { return entry.type == type; });
    }
    sdk::AffinityRoll roll{result};
    Dispatch(PatchPoint::AffinityRollPostfix, roll);
    std::array<bool, 256> seen{};
    std::erase_if(result, [&](auto type) {
        if (!IsRegisteredAffinity(type) || seen[type]) return true;
        seen[type] = true;
        return false;
    });
}

void randomAffinitiesDetour(SafetyHookContext& ctx) {
    auto& affinities = *reinterpret_cast<std::vector<AffinityType>*>(ctx.ebp - 0x28);
    for (auto& affinity : sdk::Affinity::affinities.entries) {
        if (affinity.availableToRandom && !affinity.skills.empty())
            affinities.push_back(static_cast<AffinityType>(affinity.index));
    }
    if (HasGameplayPatches(sdk::Affinity::Roll)) {
        auto& result = **reinterpret_cast<std::vector<AffinityType>**>(ctx.ebp - 0x18);
        RollAffinities(affinities, result);
        ctx.eip = moduleBaseAddress + 0x31E413;
        return;
    }
    // Adding custom affinities can move the vector, the shuffle still has its old end in ESI
    ctx.esi = reinterpret_cast<uintptr_t>(affinities.data() + affinities.size());
}

namespace sdk::Affinity {
    static void LoadQueuedAssets() {
        for (auto affinity : affinities.TakeQueuedAssets()) affinity->LoadIcon();
    }

    ModdedAffinity* ModdedAffinity::LoadIcon() {
        if (!_iconLoaded)
            _iconLoaded = Resources::LoadIconFrame(iconFrame, "affinities/affinity_icons.png", mod_path, 14);
        return this;
    }

    ModdedAffinity* ModdedAffinity::LoadAssets() {
        affinities.assetLoadQueue.push_back(this);
        return this;
    }

    std::optional<ModdedAffinity*> RegisterFromPath(fs::path affinityPath, std::string displayName, uint levels, bool loadAssets) {
        if (!fs::is_directory(affinityPath)) {
            affinityLogger.LogError("Affinity folder does not exist: " + affinityPath.string());
            return std::nullopt;
        }
        if (auto existing = affinities.Find(displayName)) {
            affinityLogger.LogWarning("Affinity already registered: " + displayName);
            return existing;
        }
        if (!levels) {
            affinityLogger.LogError("Affinity needs at least one skill: " + displayName);
            return std::nullopt;
        }
        // Random's affinity IDs are sent as bytes when joining a game
        if (NUM_AFFINITY_TYPES + affinities.entries.size() > 255) {
            affinityLogger.LogError("No affinity IDs left for: " + displayName);
            return std::nullopt;
        }
        auto& affinity = affinities.Add(displayName, affinityPath, NUM_AFFINITY_TYPES);
        SaveSelections::Register(SaveSelections::Affinity, affinity.index, displayName);
        affinity.skills.resize(levels);
        if (loadAssets)
            affinity.LoadAssets();
        return &affinity;
    }

    std::optional<ModdedAffinity*> Register(std::string displayName, uint levels, bool loadAssets) {
        return Register(displayName, displayName, levels, loadAssets);
    }

    std::optional<ModdedAffinity*> Register(std::string affinityName, std::string displayName, uint levels, bool loadAssets) {
        auto path = GetContentPath("affinities", affinityName);
        if (!path) return std::nullopt;
        return RegisterFromPath(*path, displayName, levels, loadAssets);
    }

    // Older mods import Register with a path under this name
    ACOLYTE_API std::optional<ModdedAffinity*> Register(fs::path customPath, std::string displayName, uint levels, bool loadAssets) {
        return RegisterFromPath(customPath, displayName, levels, loadAssets);
    }

    std::optional<ModdedAffinity*> GetByName(std::string displayName) {
        return affinities.Find(displayName);
    }

    std::optional<ModdedAffinity*> GetByIndex(int gameIndex) {
        if (gameIndex < NUM_AFFINITY_TYPES) return std::nullopt;
        return GetByModdedIndex(gameIndex - NUM_AFFINITY_TYPES);
    }

    std::optional<ModdedAffinity*> GetByModdedIndex(int moddedIndex) {
        return affinities.Find(moddedIndex);
    }

    bool IsModdedAffinity(int gameIndex) {
        return gameIndex >= NUM_AFFINITY_TYPES;
    }

    static bool HasClass(int classIndex) {
        return (classIndex >= CLASS_KNIGHT && classIndex <= CLASS_SKELETON) || sdk::PlayerClass::GetByIndex(classIndex);
    }

    bool SetClassAffinities(int classIndex, std::vector<AffinityType> affinities) {
        if (!HasClass(classIndex)) return false;
        std::vector<AffinityType> selected;
        for (auto type : affinities) {
            if (!IsRegisteredAffinity(type)) return false;
            if (type == STATS) continue; // populateAffinities adds these itself
            if (std::find(selected.begin(), selected.end(), type) == selected.end())
                selected.push_back(type);
        }
        // Reconnect sends the tree count as a byte, including the five stat trees
        if (selected.size() > 250) return false;
        classAffinities[classIndex] = std::move(selected);
        return true;
    }

    bool SetClassStatTrees(int classIndex, std::vector<PlayerStat> stats) {
        if (!HasClass(classIndex)) return false;
        std::array<bool, NUM_PLAYER_STATS> selected{};
        for (auto stat : stats) {
            if (stat != STR_STAT && stat != DEX_STAT && stat != VIT_STAT && stat != INT_STAT && stat != LUK_STAT)
                return false;
            selected[stat] = true;
        }
        classStatTrees[classIndex] = selected;
        return true;
    }

    ::Affinity* Find(::Player* player, int affinityType) {
        if (!player) return nullptr;
        for (auto* affinity : player->affinities) {
            if (affinity && affinity->affinityType == affinityType) return affinity;
        }
        return nullptr;
    }

    void InitAffinity() {
        AffinityConstructor = reinterpret_cast<AffinityConstructorFn>(moduleBaseAddress + 0xEC060);
        PopulateAffinities = reinterpret_cast<PopulateAffinitiesFn>(moduleBaseAddress + 0x30A8C0);
        SetSpriteFrame = reinterpret_cast<SetSpriteFrameFn>(moduleBaseAddress + 0x3B9C20);
        // Keep the native destructor and getStat
        customAffinityVTable = *reinterpret_cast<AffinityVTable*>(moduleBaseAddress + 0x71A690);
        customAffinityVTable.initSkillStrings = reinterpret_cast<decltype(customAffinityVTable.initSkillStrings)>(initCustomAffinity);
        customAffinityVTable.levelUp = reinterpret_cast<decltype(customAffinityVTable.levelUp)>(levelUpCustomAffinity);

        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0xECB70),
            &getNewAffinityDetour, reinterpret_cast<void**>(&pOriginalGetNewAffinity));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x309F40),
            &setClassAffinitiesDetour, reinterpret_cast<void**>(&pOriginalSetStartingAffinities));
        static SafetyHookMid applySkillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2FD4D1), applyAffinitySkillDetour);
        static SafetyHookMid reconnectSkillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2EDDFE), reconnectAffinitySkillDetour);
        static SafetyHookMid reconnectLimitHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2EDD36), reconnectAffinityLimitDetour);
        static SafetyHookMid affinityIconHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0xEC2F0), affinityIconDetour);
        static SafetyHookMid singleLevelHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x314800), singleAffinityLevelDetour);
        static SafetyHookMid cycleAffinityTabHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x31DBBD), cycleAffinityTabDetour);
        static SafetyHookMid affinityInputHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C52C9),
            [](SafetyHookContext& ctx) { CheckAffinitySelection(reinterpret_cast<PlayerMenu*>(ctx.eax)); });
        static SafetyHookMid affinityMenuHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x311283),
            [](SafetyHookContext& ctx) { CheckAffinitySelection(reinterpret_cast<PlayerMenu*>(ctx.edi)); });
        static SafetyHookMid randomAffinitiesHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x31E37C), randomAffinitiesDetour);
        ConnectAssetLoader(LoadQueuedAssets);
    }
    SDK_REGISTER(InitAffinity);
}
