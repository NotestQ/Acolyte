#include <gameplay_patches.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <intrin.h>

using sdk::detail::PatchPoint;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
using SpawnLoot = bool(__thiscall*)(Monster*, bool);
static SpawnLoot spawnLoot, mimicLoot, sprigganLoot;
static void(__thiscall* storeItem)(Item*, std::shared_ptr<Item>);
static bool(__thiscall* setContents)(Mimic*, std::vector<std::shared_ptr<Item>>);
static thread_local Monster* dropping;

template<SpawnLoot& original>
static bool __fastcall dropLoot(Monster* monster, void*, bool goldOnly) {
    if (monster->clientSide || !HasGameplayPatches(PatchPoint::MonsterDropLootPrefix, PatchPoint::MonsterDropLootPostfix))
        return original(monster, goldOnly);
    PatchScope scope(dropping, *monster);
    return original(monster, goldOnly);
}

template<class Place>
static void placeReward(Item* container, std::shared_ptr<Item> item, Place place) {
    auto original = item;
    sdk::MonsterDrop drop{*dropping, container, item};
    if (!Decide<sdk::MonsterDropPrefix>(PatchPoint::MonsterDropLootPrefix, drop)) item.reset();
    else if (item != original && item && item->level && item->level != dropping->level) item = original;
    place(item);
    sdk::DroppedLoot result{*dropping, container, item.get()};
    Dispatch(PatchPoint::MonsterDropLootPostfix, result);
}

bool DropMonsterItem(Level* level, const std::shared_ptr<Entity>& entity, uintptr_t caller, AddEntityFn add) {
    if (!dropping || dropping->level != level || !entity || entity->type != TYPE_ITEM) return false;
    auto site = caller - moduleBaseAddress;
    if (site != 0x2B41EC && site != 0x2B19C2 && site != 0x3B6C26) return false;
    placeReward(nullptr, std::static_pointer_cast<Item>(entity), [&](auto& item) {
        if (item) add(level, item);
    });
    return true;
}

static void __fastcall storeReward(Item* sack, void*, std::shared_ptr<Item> item) {
    auto caller = uintptr_t(_ReturnAddress()) - moduleBaseAddress;
    if (!dropping || !item || (caller != 0x2B3DBB && caller != 0x2B3ECD && caller != 0x2B3FDE && caller != 0x2B41C6))
        return storeItem(sack, item);
    placeReward(sack, item, [&](auto& reward) {
        if (reward && reward.get() != sack) storeItem(sack, reward);
        else reward.reset();
    });
}

static bool __fastcall releaseContents(Mimic* mimic, void*, std::vector<std::shared_ptr<Item>> contents) {
    if (dropping != mimic || uintptr_t(_ReturnAddress()) != moduleBaseAddress + 0x2B1AFC)
        return setContents(mimic, std::move(contents));
    // These items are already in the level. setContents uncovers them when the mimic dies
    auto released = mimic->contents;
    bool result = setContents(mimic, std::move(contents));
    if (!result) return false;
    auto add = reinterpret_cast<AddEntityFn>(moduleBaseAddress + 0x24AFC0);
    for (auto& original : released) {
        if (!original) continue;
        placeReward(nullptr, original, [&](auto& reward) {
            if (reward == original) return;
            original->insideShrineOrChest = true;
            original->die = true;
            if (reward) add(mimic->level, reward);
        });
    }
    return result;
}

static void selectTarget(SafetyHookContext& ctx) {
    auto monster = *reinterpret_cast<Monster**>(ctx.ebp - 0x48);
    if (monster->clientSide || !GetGameplayPatches(PatchPoint::MonsterSelectTargetPrefix)) return;
    auto& native = *reinterpret_cast<std::shared_ptr<Unit>*>(ctx.ebp - 0x18);
    // If the search came back empty the game keeps its current target
    auto original = native ? native : monster->targetUnit;
    auto target = original;
    sdk::TargetChoice choice{*monster, target};
    Dispatch(PatchPoint::MonsterSelectTargetPrefix, choice);
    if (target == original || (target && (target->level != monster->level || target->die))) return;
    native = target;
    if (!target) monster->targetUnit.reset();
}

static void selectedTarget(SafetyHookContext& ctx) {
    auto monster = *reinterpret_cast<Monster**>(ctx.ebp - 0x48);
    if (monster->clientSide || !GetGameplayPatches(PatchPoint::MonsterSelectTargetPostfix)) return;
    auto target = monster->targetUnit;
    sdk::TargetChosen result{*monster, target.get()};
    Dispatch(PatchPoint::MonsterSelectTargetPostfix, result);
}

static void InitMonsterPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2B3A80), dropLoot<spawnLoot>, reinterpret_cast<void**>(&spawnLoot));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2B18D0), dropLoot<mimicLoot>, reinterpret_cast<void**>(&mimicLoot));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3B6B60), dropLoot<sprigganLoot>, reinterpret_cast<void**>(&sprigganLoot));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2320A0), storeReward, reinterpret_cast<void**>(&storeItem));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2B0F90), releaseContents, reinterpret_cast<void**>(&setContents));
    static SafetyHookMid choice = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0xDF358), selectTarget);
    static SafetyHookMid chosen = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0xDF3A7), selectedTarget);
}
SDK_REGISTER(InitMonsterPatches);
