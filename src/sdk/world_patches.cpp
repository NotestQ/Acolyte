#include <gameplay_patches.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <cmath>
#include <intrin.h>

using sdk::detail::PatchPoint;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
using StartSwing = void(__vectorcall*)(Weapon*, void*, float, float, float, int, bool, int);
static StartSwing startSwing;
static void(__thiscall* stopSwing)(Weapon*);
static void(__thiscall* attachItem)(Weapon*, std::shared_ptr<Item>);
static void(__thiscall* stepBonfire)(Bonfire*);
static void(__thiscall* offer)(Bonfire*, const std::shared_ptr<Item>&);
static ItemType(__thiscall* rollItem)(ItemGenerator*, ItemPool*, int, std::vector<ItemType>*, int);

struct RollContext {
    std::optional<ItemPoolType> root, pool;
    int itemLevel;
};
static thread_local RollContext* currentRoll;

static ItemType __fastcall rollItemDetour(ItemGenerator* generator, void*, ItemPool* pool, int itemLevel, std::vector<ItemType>* exclude, int tries) {
    if (!HasGameplayPatches(PatchPoint::LootRollPrefix, PatchPoint::LootRollPostfix))
        return rollItem(generator, pool, itemLevel, exclude, tries);
    RollContext roll{{}, {}, itemLevel};
    for (auto& [type, entry] : generator->itemPools) {
        if (&entry == pool) {
            roll.pool = type;
            break;
        }
    }
    // A mod can start another roll while the game is rolling a subpool
    bool subpool = uintptr_t(_ReturnAddress()) == moduleBaseAddress + 0x245716;
    roll.root = subpool && currentRoll ? currentRoll->root : roll.pool;
    PatchScope scope(currentRoll, roll);
    return rollItem(generator, pool, itemLevel, exclude, tries);
}

static void __vectorcall startAttack(Weapon* weapon, void*, float, float, float knockback, int damage, bool critical, int faction) {
    if (weapon->clientSide || weapon->isDaggerThrown || !HasGameplayPatches(PatchPoint::WeaponStartAttackPrefix, PatchPoint::WeaponStartAttackPostfix))
        return startSwing(weapon, nullptr, 0, 0, knockback, damage, critical, faction);
    auto wielder = weapon->parent;
    sdk::Attack attack{*weapon, wielder.get()};
    Dispatch(PatchPoint::WeaponStartAttackPrefix, attack);
    startSwing(weapon, nullptr, 0, 0, knockback, damage, critical, faction);
    if (weapon->swinging) Dispatch(PatchPoint::WeaponStartAttackPostfix, attack);
}

static void __fastcall releaseAttack(Weapon* weapon, void*) {
    if (weapon->clientSide || !weapon->swinging || weapon->stopSwingTriggered ||
        !HasGameplayPatches(PatchPoint::WeaponReleaseAttackPrefix, PatchPoint::WeaponReleaseAttackPostfix)) return stopSwing(weapon);
    auto wielder = weapon->parent;
    sdk::Attack attack{*weapon, wielder.get()};
    Dispatch(PatchPoint::WeaponReleaseAttackPrefix, attack);
    stopSwing(weapon);
    Dispatch(PatchPoint::WeaponReleaseAttackPostfix, attack);
}

static void FinishSwing(SafetyHookContext& ctx, uintptr_t weaponAddress) {
    auto& weapon = *reinterpret_cast<Weapon*>(weaponAddress);
    if (weapon.clientSide || !weapon.swinging || !HasGameplayPatches(PatchPoint::WeaponResolveAttackPrefix, PatchPoint::WeaponResolveAttackPostfix)) return;
    auto wielder = weapon.parent;
    sdk::Attack attack{weapon, wielder.get()};
    Dispatch(PatchPoint::WeaponResolveAttackPrefix, attack);
    weapon.swinging = false;
    sdk::AttackResult result{attack, !weapon.hitCounts.empty(), weapon.totalRealDamageDealt};
    Dispatch(PatchPoint::WeaponResolveAttackPostfix, result);
    ctx.eip += 7; // We already cleared swinging before the postfix
}

static void finishSwingDetour(SafetyHookContext& ctx) { FinishSwing(ctx, ctx.esi); }

static void __fastcall attachProjectile(Weapon* weapon, void*, std::shared_ptr<Item> item) {
    auto projectile = weapon->currProjectile;
    if (!projectile || !item || weapon->clientSide) return attachItem(weapon, item);
    sdk::ProjectileItem source{*weapon, *item, *projectile};
    Dispatch(PatchPoint::WeaponProjectileSourcePrefix, source);
    if (weapon->currProjectile != projectile) return;
    attachItem(weapon, item);
    if (item->attachedProjectile.lock() == projectile) Dispatch(PatchPoint::WeaponProjectileSourcePostfix, source);
}

static void offeringValue(SafetyHookContext& ctx) {
    auto& bonfire = *reinterpret_cast<Bonfire*>(ctx.esi);
    if (bonfire.clientSide) return;
    int value = int(ctx.edx);
    sdk::Offering offering{bonfire, *reinterpret_cast<Item*>(ctx.ebx), value};
    ctx.edx = Decide<sdk::OfferingPrefix>(PatchPoint::BonfireOfferPrefix, offering) ? value : 0;
}

static void __fastcall offerItem(Bonfire* bonfire, void*, const std::shared_ptr<Item>& item) {
    if (!item || bonfire->clientSide) return offer(bonfire, item);
    auto held = item;
    bool alreadyOffered = held->sacrificed;
    offer(bonfire, held);
    sdk::OfferingResult result{*bonfire, *held, !alreadyOffered && held->sacrificed};
    Dispatch(PatchPoint::BonfireOfferPostfix, result);
}

static void lootCandidates(SafetyHookContext& ctx) {
    if (!currentRoll || !GetGameplayPatches(PatchPoint::LootRollPrefix)) return;
    auto& items = *reinterpret_cast<std::vector<ItemRarity>*>(ctx.ebp - 0x38);
    sdk::LootPool pool{items, currentRoll->root, currentRoll->pool, currentRoll->itemLevel};
    Dispatch(PatchPoint::LootRollPrefix, pool);
    float total = 0;
    std::erase_if(items, [&](auto& item) {
        if (item.type < 0 || item.type >= ITEMTYPE_UNKNOWN || !(item.rarityPart > 0) ||
            !std::isfinite(total + item.rarityPart)) return true;
        total += item.rarityPart;
        return false;
    });
    // Mods can change the list, update the pointers and total weight the game cached before the roll
    ctx.ecx = reinterpret_cast<uintptr_t>(items.data());
    ctx.edi = ctx.ecx + items.size() * sizeof(ItemRarity);
    *reinterpret_cast<float*>(ctx.ebp + 8) = total;
}

static void rolledLoot(SafetyHookContext& ctx) {
    if (!currentRoll) return;
    auto type = static_cast<ItemType>(ctx.edi);
    sdk::LootRoll roll{type, currentRoll->root, currentRoll->pool, currentRoll->itemLevel};
    Dispatch(PatchPoint::LootRollPostfix, roll);
    if (type >= 0 && type <= ITEMTYPE_UNKNOWN) ctx.edi = type;
}

static void __fastcall bonfireStep(Bonfire* bonfire, void*) {
    HealingSource healing(bonfire);
    stepBonfire(bonfire);
}

static void InitWorldPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x245540), rollItemDetour, reinterpret_cast<void**>(&rollItem));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0xFFA20), bonfireStep, reinterpret_cast<void**>(&stepBonfire));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F25F0), startAttack, reinterpret_cast<void**>(&startSwing));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F34C0), releaseAttack, reinterpret_cast<void**>(&stopSwing));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F5F60), attachProjectile, reinterpret_cast<void**>(&attachItem));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1025A0), offerItem, reinterpret_cast<void**>(&offer));
    static SafetyHookMid offeringHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x102661), offeringValue);
    static SafetyHookMid lootHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x245886), lootCandidates);
    static SafetyHookMid rolledHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x245959), rolledLoot);
    static SafetyHookMid finishHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3EFA64), finishSwingDetour);
    static SafetyHookMid lastFrameHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F04EB), finishSwingDetour);
    static SafetyHookMid endFrameHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F0546), finishSwingDetour);
    static SafetyHookMid noArrowHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F2E4F), [](SafetyHookContext& ctx) {
        FinishSwing(ctx, ctx.ebx);
    });
    static SafetyHookMid releaseHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F35CE), finishSwingDetour);
    static SafetyHookMid cancelHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3F38F1), [](SafetyHookContext& ctx) {
        FinishSwing(ctx, ctx.edi);
    });
}
SDK_REGISTER(InitWorldPatches);
