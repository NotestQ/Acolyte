#include <gameplay_patches.h>
#include <Acolyte/unit.h>
#include <Acolyte/extradata.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <algorithm>

using sdk::detail::PatchPoint;
using HurtFn = int(__thiscall*)(Player*, DamageEventMeta&);
using UnitHurtFn = int(__thiscall*)(Unit*, DamageEventMeta&);
using HealFn = void(__thiscall*)(Player*, int);
static HurtFn originalHurt;
static UnitHurtFn originalUnitHurt;
static HealFn originalHeal;
static bool(__thiscall* playerIsDead)(Player*);

thread_local Entity* HealingSource::current;

void sdk::Unit::Heal(::Unit& unit, int amount, ::Entity* source) {
    HealingSource healing(source);
    using HealUnit = void(__thiscall*)(::Unit*, int);
    reinterpret_cast<HealUnit*>(unit.vtable)[0x6C / sizeof(void*)](&unit, amount);
}

struct UnitHit {
    Unit* unit;
    Player* player;
    bool applyToUnit;
    int calculated;
    float previousHp;
};

// A hit can cause another hit before Unit::hurt returns
static thread_local UnitHit* currentHit;

static sdk::DamageInfo GetDamageInfo(Player& player, DamageEventMeta& meta) {
    return {player, meta.type, meta.critical, meta.source.get(), meta.instigator.get()};
}

static sdk::UnitDamageInfo GetDamageInfo(Unit& unit, DamageEventMeta& meta) {
    return {unit, meta.type, meta.critical, meta.source.get(), meta.instigator.get()};
}

static bool ResolvesPlayerHit(Player* player) {
    return !player->serverSide && !player->netServerDoHurt;
}

namespace {
    struct LastDeath {
        bool lethalHit = false;
        bool reported = false;
        std::weak_ptr<Entity> source, instigator;
    };
}

static void observeDeath(Unit& unit, DamageEventMeta* hit = nullptr) {
    if (!HasGameplayPatches(PatchPoint::UnitDeathPrefix, PatchPoint::UnitDeathPostfix)) return;
    auto player = unit.type == TYPE_PLAYER ? static_cast<Player*>(&unit) : nullptr;
    if (unit.clientSide && !player) return;
    auto data = sdk::ExtraData::Find<LastDeath>(&unit);
    // The game also sets die when it removes a living unit from the level
    bool dead = player ? hit || playerIsDead(player)
                       : unit.die && (unit.hp <= 0 || (data && data->lethalHit));
    if (!dead) {
        // isDead can stay false during the death animation
        if (data && data->reported && ((player && player->serverSide) || (!unit.die && unit.hp > 0))) *data = {};
        return;
    }
    if (!data) data = sdk::ExtraData::Attach<LastDeath>(&unit);
    if (data->reported) return;
    data->reported = true;
    auto source = hit && hit->source ? hit->source : data->source.lock();
    auto instigator = hit && hit->instigator ? hit->instigator : data->instigator.lock();
    if (!instigator && source && source->type == TYPE_WEAPON) instigator = static_cast<Weapon*>(source.get())->parent;
    sdk::Death death{unit, source.get(), instigator.get()};
    Dispatch(PatchPoint::UnitDeathPrefix, death);
    Dispatch(PatchPoint::UnitDeathPostfix, death);
}

static void playerDeath(SafetyHookContext& ctx) {
    auto player = reinterpret_cast<Player*>(ctx.edi);
    if (!ResolvesPlayerHit(player) || !HasGameplayPatches(PatchPoint::UnitDeathPrefix, PatchPoint::UnitDeathPostfix)) return;
    // Player::hurt can lose the source when it copies the hit
    auto resolved = *reinterpret_cast<DamageEventMeta*>(ctx.ebp - 0xB4);
    auto original = *reinterpret_cast<DamageEventMeta**>(ctx.ebp + 8);
    if (!resolved.source) resolved.source = original->source;
    if (!resolved.instigator) resolved.instigator = original->instigator;
    observeDeath(*player, &resolved);
}

static void deathAtStep(SafetyHookContext& ctx) {
    auto entity = reinterpret_cast<Entity*>(ctx.ecx);
    if (entity && entity->isUnit) observeDeath(*static_cast<Unit*>(entity));
}

static int __fastcall hurtDetour(Player* player, void*, DamageEventMeta& incoming) {
    // The server replays the client's hit and restores the player's HP afterwards
    if (!ResolvesPlayerHit(player) || !HasGameplayPatches(PatchPoint::HurtPrefix, PatchPoint::HurtPostfix))
        return originalHurt(player, incoming);

    DamageEventMeta meta = incoming;
    sdk::IncomingDamage prefix{*player, meta.type, meta.critical, meta.source, meta.instigator, meta.damageAmount};
    bool allowed = Decide<sdk::HurtPrefix>(PatchPoint::HurtPrefix, prefix);
    if (meta.type < DAMAGE_PHYSICAL || meta.type > DAMAGE_NONE) meta.type = incoming.type;
    if (!allowed) {
        sdk::HurtPostfix postfix{GetDamageInfo(*player, meta), sdk::HitOutcome::Cancelled, 0};
        Dispatch(PatchPoint::HurtPostfix, postfix);
        return 0;
    }

    float previousHp = player->hp;
    int result = originalHurt(player, meta);

    sdk::HurtPostfix postfix{GetDamageInfo(*player, meta), static_cast<sdk::HitOutcome>(result), (std::max)(0.f, previousHp - player->hp)};
    Dispatch(PatchPoint::HurtPostfix, postfix);
    return result;
}

static int __fastcall unitHurtDetour(Unit* unit, void*, DamageEventMeta& incoming) {
    Player* player = unit->type == TYPE_PLAYER ? static_cast<Player*>(unit) : nullptr;
    bool resolvesHit = player ? ResolvesPlayerHit(player) : !unit->clientSide;
    bool patchHurt = resolvesHit && HasGameplayPatches(PatchPoint::UnitHurtPrefix, PatchPoint::UnitHurtPostfix);
    bool applyToUnit = resolvesHit && HasGameplayPatches(PatchPoint::UnitApplyDamagePrefix, PatchPoint::UnitApplyDamagePostfix);
    bool applyToPlayer = player && resolvesHit && HasGameplayPatches(PatchPoint::ApplyDamagePrefix, PatchPoint::ApplyDamagePostfix);
    bool trackDeath = resolvesHit && HasGameplayPatches(PatchPoint::UnitDeathPrefix, PatchPoint::UnitDeathPostfix);
    if (!patchHurt && !applyToUnit && !applyToPlayer && !trackDeath && !currentHit)
        return originalUnitHurt(unit, incoming);

    DamageEventMeta meta = incoming;
    if (patchHurt) {
        sdk::IncomingUnitDamage prefix{*unit, meta.type, meta.critical, meta.source, meta.instigator, meta.damageAmount};
        bool allowed = Decide<sdk::UnitHurtPrefix>(PatchPoint::UnitHurtPrefix, prefix);
        if (meta.type < DAMAGE_PHYSICAL || meta.type > DAMAGE_NONE) meta.type = incoming.type;
        if (!allowed) {
            sdk::UnitHurtPostfix postfix{GetDamageInfo(*unit, meta), sdk::HitOutcome::Cancelled, 0};
            Dispatch(PatchPoint::UnitHurtPostfix, postfix);
            return 0;
        }
    }
    float previousHp = unit->hp;
    if (trackDeath && previousHp > 0 && !unit->die) {
        if (auto last = sdk::ExtraData::Find<LastDeath>(unit)) *last = {};
    }
    UnitHit hit{unit, applyToPlayer ? player : nullptr, applyToUnit};
    int result;
    {
        PatchScope scope(currentHit, hit);
        result = originalUnitHurt(unit, meta);
    }
    if (trackDeath && previousHp > 0 && (unit->die || unit->hp <= 0)) {
        auto credit = sdk::ExtraData::Attach<LastDeath>(unit);
        credit->lethalHit = true;
        credit->source = meta.source;
        credit->instigator = meta.instigator;
    }
    if (patchHurt) {
        sdk::UnitHurtPostfix postfix{GetDamageInfo(*unit, meta), static_cast<sdk::HitOutcome>(result), (std::max)(0.f, previousHp - unit->hp)};
        Dispatch(PatchPoint::UnitHurtPostfix, postfix);
    }
    return result;
}

static void applyDamagePrefix(SafetyHookContext& ctx) {
    auto unit = reinterpret_cast<Unit*>(ctx.edi);
    if (!currentHit || currentHit->unit != unit) return;
    // Unit::hurt keeps its copy of DamageEventMeta here and replaces damageAmount with the calculated damage
    auto& meta = *reinterpret_cast<DamageEventMeta*>(ctx.ebp - 0xD0);
    currentHit->calculated = meta.damageAmount;
    if (currentHit->applyToUnit) {
        sdk::UnitApplyDamagePrefix prefix{GetDamageInfo(*unit, meta), currentHit->calculated, meta.damageAmount};
        Dispatch(PatchPoint::UnitApplyDamagePrefix, prefix);
    }
    if (currentHit->player) {
        sdk::ApplyDamagePrefix prefix{GetDamageInfo(*currentHit->player, meta), currentHit->calculated, meta.damageAmount};
        Dispatch(PatchPoint::ApplyDamagePrefix, prefix);
    }
    currentHit->previousHp = unit->hp;
}

static void applyDamagePostfix(SafetyHookContext& ctx) {
    auto unit = reinterpret_cast<Unit*>(ctx.edi);
    if (!currentHit || currentHit->unit != unit) return;
    auto& meta = *reinterpret_cast<DamageEventMeta*>(ctx.ebp - 0xD0);
    float hpLost = (std::max)(0.f, currentHit->previousHp - unit->hp);
    if (currentHit->player) {
        sdk::ApplyDamagePostfix postfix{GetDamageInfo(*currentHit->player, meta), currentHit->calculated, meta.damageAmount, hpLost};
        Dispatch(PatchPoint::ApplyDamagePostfix, postfix);
    }
    if (currentHit->applyToUnit) {
        sdk::UnitApplyDamagePostfix postfix{GetDamageInfo(*unit, meta), currentHit->calculated, meta.damageAmount, hpLost};
        Dispatch(PatchPoint::UnitApplyDamagePostfix, postfix);
    }
}

static void __fastcall healDetour(Player* player, void*, int amount) {
    if (player->clientSide || !HasGameplayPatches(PatchPoint::HealPrefix, PatchPoint::HealPostfix))
        return originalHeal(player, amount);
    sdk::Healing prefix{*player, amount, HealingSource::current};
    bool heal = Decide<sdk::HealPrefix>(PatchPoint::HealPrefix, prefix);
    float previousHp = player->hp;
    if (heal) originalHeal(player, amount);
    sdk::HealPostfix postfix{*player, amount, (std::max)(0.f, player->hp - previousHp), !heal, HealingSource::current};
    Dispatch(PatchPoint::HealPostfix, postfix);
}

static void InitDamagePatches() {
    uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
    playerIsDead = reinterpret_cast<decltype(playerIsDead)>(moduleBaseAddress + 0x2FCB40);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2F9020), hurtDetour, reinterpret_cast<void**>(&originalHurt));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E6AA0), unitHurtDetour, reinterpret_cast<void**>(&originalUnitHurt));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2F8E50), healDetour, reinterpret_cast<void**>(&originalHeal));
    static SafetyHookMid diedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2FC7BC), playerDeath);
    static SafetyHookMid stepHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1B3FCD), deathAtStep);
    static SafetyHookMid removeHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1B4B8B), deathAtStep);
    static SafetyHookMid removeLastHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1B4E90), deathAtStep);
    static SafetyHookMid beforeHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E772B), applyDamagePrefix);
    static SafetyHookMid afterHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E774E), applyDamagePostfix);
}
SDK_REGISTER(InitDamagePatches);
