#include <gameplay_patches.h>
#include <game_memory.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>

using sdk::detail::PatchPoint;
using sdk::StatusResult;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static void(__thiscall* addStatus)(Unit*, StatusEffect*);
static void(__thiscall* removeStatus)(Unit*, StatusEffectType);
struct StatusAttempt {
    StatusEffect* incoming;
    sdk::StatusResult result = StatusResult::Ignored;
};
static thread_local StatusAttempt* applying;

static void __fastcall applyDetour(Unit* unit, void*, StatusEffect* effect) {
    if (!effect || unit->clientSide || !HasGameplayPatches(PatchPoint::UnitApplyStatusEffectPrefix, PatchPoint::UnitApplyStatusEffectPostfix))
        return addStatus(unit, effect);
    int duration = effect->duration;
    auto type = effect->statusType;
    sdk::StatusApplication change{{*unit, type}, duration, effect->strength, effect->instigator};
    bool allowed = Decide<sdk::ApplyStatusPrefix>(PatchPoint::UnitApplyStatusEffectPrefix, change);
    if (type < STATUS_HEALING || type > STATUS_GOD_FIST) type = effect->statusType;
    sdk::StatusChanged result{{*unit, type}, StatusResult::Ignored};
    if (allowed) {
        auto owner = type != effect->statusType ? std::static_pointer_cast<Unit>(unit->weak_from_this().lock()) : nullptr;
        if (owner) {
            // The constructor sets the sprite, stacking rules and timers for the new effect
            using Constructor = StatusEffect*(__thiscall*)(StatusEffect*, const std::shared_ptr<Unit>&, StatusEffectType, int, float);
            auto construct = reinterpret_cast<Constructor>(moduleBaseAddress + 0x3BF640);
            std::unique_ptr<StatusEffect, void(*)(StatusEffect*)> old(effect, [](StatusEffect* value) { value->vtable->destroy(value, 1); });
            effect = ConstructGameObject<StatusEffect>(moduleBaseAddress, construct, owner, type, duration, old->strength);
            effect->instigator = old->instigator;
        }
        else {
            result.type = effect->statusType;
            if (effect->durationTimer == effect->duration) effect->durationTimer = duration;
            effect->duration = duration;
        }
        StatusAttempt attempt{effect};
        PatchScope scope(applying, attempt);
        addStatus(unit, effect);
        result.result = attempt.result;
    }
    else {
        // addStatus takes ownership even when the unit is immune
        effect->vtable->destroy(effect, 1);
        result.result = StatusResult::Cancelled;
    }
    Dispatch(PatchPoint::UnitApplyStatusEffectPostfix, result);
}

static void __fastcall removeDetour(Unit* unit, void*, StatusEffectType type) {
    if (unit->clientSide || !HasGameplayPatches(PatchPoint::UnitRemoveStatusEffectPrefix, PatchPoint::UnitRemoveStatusEffectPostfix))
        return removeStatus(unit, type);
    auto original = type;
    sdk::RequestedStatus change{*unit, type};
    bool allowed = Decide<sdk::RemoveStatusPrefix>(PatchPoint::UnitRemoveStatusEffectPrefix, change);
    if (type < STATUS_HEALING || type > STATUS_GOD_FIST) type = original;
    sdk::StatusChanged result{{*unit, type}, StatusResult::Cancelled};
    if (allowed) {
        using GetStatus = StatusEffect*(__thiscall*)(Unit*, StatusEffectType);
        auto effect = reinterpret_cast<GetStatus>(moduleBaseAddress + 0x3E8460)(unit, type);
        removeStatus(unit, type);
        result.result = effect ? StatusResult::Removed : StatusResult::Ignored;
    }
    Dispatch(PatchPoint::UnitRemoveStatusEffectPostfix, result);
}

static void InitStatusPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E8080), applyDetour, reinterpret_cast<void**>(&addStatus));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E84B0), removeDetour, reinterpret_cast<void**>(&removeStatus));
    static SafetyHookMid addedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3E81BB), [](SafetyHookContext& ctx) {
        if (applying && applying->incoming == reinterpret_cast<StatusEffect*>(ctx.esi)) applying->result = StatusResult::Added;
    });
    // addEffect ignores the incoming effect if the old one has at least as much time left
    static SafetyHookMid refreshedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3C3711), [](SafetyHookContext& ctx) {
        if (applying && applying->incoming == reinterpret_cast<StatusEffect*>(ctx.ebx)) applying->result = StatusResult::Refreshed;
    });
}
SDK_REGISTER(InitStatusPatches);
