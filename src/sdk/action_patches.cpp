#include <gameplay_patches.h>
#include <Acolyte/item.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <intrin.h>

using sdk::detail::PatchPoint;
using sdk::PlayerForm;
using PlayerAction = void(__thiscall*)(Player*);
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static PlayerAction attack, jump, startRoll, toSkeleton, toLiving, toWraith;
static void(__thiscall* revive)(Player*, bool);
static Item*(__thiscall* setCursed)(Item*, bool, bool);
static thread_local sdk::ActionResult* attacking;
static thread_local sdk::ActionResult* jumping;

static void runAction(Player& player, PlayerAction original, PatchPoint prefix, PatchPoint postfix,
                      sdk::ActionResult*& current) {
    if (player.clientSide || !HasGameplayPatches(prefix, postfix)) return original(&player);
    sdk::PlayerAction action{player};
    sdk::ActionResult result{action, false};
    if (Decide<sdk::ActionPrefix>(prefix, action)) {
        ScopedValue scope(current, &result);
        original(&player);
    }
    Dispatch(postfix, result);
}

static void __fastcall attackDetour(Player* player, void*) {
    runAction(*player, attack, PatchPoint::PlayerAttackPrefix, PatchPoint::PlayerAttackPostfix, attacking);
}

static void __fastcall jumpDetour(Player* player, void*) {
    runAction(*player, jump, PatchPoint::PlayerJumpPrefix, PatchPoint::PlayerJumpPostfix, jumping);
}

static void beganAttack(SafetyHookContext& ctx) {
    if (attacking && &attacking->player == reinterpret_cast<Player*>(ctx.edi)) attacking->started = true;
}

static void beganJump(SafetyHookContext& ctx) {
    // jumpHeld is set even when the player can't jump, check where the game sets didJump
    if (jumping && &jumping->player == reinterpret_cast<Player*>(ctx.esi)) jumping->started = true;
}

static void __fastcall rollDetour(Player* player, void*) {
    if (player->clientSide) return startRoll(player);
    sdk::PlayerAction action{*player};
    bool allowed = Decide<sdk::ActionPrefix>(PatchPoint::PlayerStartRollPrefix, action);
    if (allowed) startRoll(player);
    sdk::ActionResult result{action, allowed && player->rolling};
    Dispatch(PatchPoint::PlayerStartRollPostfix, result);
}

static PlayerForm currentForm(Player& player) {
    if (player.isSpectatingWraith) return PlayerForm::Wraith;
    return player.isSkeleton ? PlayerForm::Skeleton : PlayerForm::Living;
}

static void changeForm(Player& player, PlayerForm to, PlayerAction original) {
    auto from = currentForm(player);
    if (player.clientSide || from == to) return original(&player);
    sdk::FormChange change{player, from, to};
    Dispatch(PatchPoint::PlayerChangeFormPrefix, change);
    original(&player);
    change.to = currentForm(player);
    Dispatch(PatchPoint::PlayerChangeFormPostfix, change);
}

static void __fastcall skeletonDetour(Player* player, void*) { changeForm(*player, PlayerForm::Skeleton, toSkeleton); }
static void __fastcall livingDetour(Player* player, void*) { changeForm(*player, PlayerForm::Living, toLiving); }
static void __fastcall wraithDetour(Player* player, void*) { changeForm(*player, PlayerForm::Wraith, toWraith); }

static void __fastcall reviveDetour(Player* player, void*, bool effects) {
    // Both wraith conversions call revive(false) to reset the player during the swap
    auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - moduleBaseAddress;
    if (player->clientSide || caller == 0x302801 || caller == 0x2D6711) return revive(player, effects);
    sdk::RevivePrefix event{*player, effects};
    Dispatch(PatchPoint::PlayerRevivePrefix, event);
    revive(player, effects);
    sdk::Revival result{*player, effects};
    Dispatch(PatchPoint::PlayerRevivePostfix, result);
}

static Item* __fastcall curseDetour(Item* item, void*, bool cursed, bool permanent) {
    sdk::CurseChange change{*item, cursed, permanent};
    bool allowed = Decide<sdk::CursePrefix>(PatchPoint::ItemSetCursedPrefix, change);
    if ((!cursed || !permanent) && sdk::Item::HasAbsoluteCurse(*item)) allowed = false;
    if (allowed) setCursed(item, cursed, permanent);
    sdk::CurseResult result{*item, cursed, permanent, allowed && item->cursed == cursed && item->permanentCursed == permanent};
    Dispatch(PatchPoint::ItemSetCursedPostfix, result);
    return item;
}

static void InitActionPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D2190), attackDetour, reinterpret_cast<void**>(&attack));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D0610), jumpDetour, reinterpret_cast<void**>(&jump));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2CCB80), rollDetour, reinterpret_cast<void**>(&startRoll));
    static SafetyHookMid swingHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D3C59), beganAttack);
    static SafetyHookMid throwingHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D27AB), beganAttack);
    static SafetyHookMid jumpedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D150B), beganJump);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D64C0), skeletonDetour, reinterpret_cast<void**>(&toSkeleton));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D6650), livingDetour, reinterpret_cast<void**>(&toLiving));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3027F0), wraithDetour, reinterpret_cast<void**>(&toWraith));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D6890), reviveDetour, reinterpret_cast<void**>(&revive));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x231010), curseDetour, reinterpret_cast<void**>(&setCursed));
}
SDK_REGISTER(InitActionPatches);
