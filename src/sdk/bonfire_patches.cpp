#include <gameplay_patches.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>

using sdk::detail::PatchPoint;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static void(__thiscall* cook)(Bonfire*, const std::shared_ptr<Unit>&, const std::shared_ptr<Player>&);
static thread_local sdk::Cooked* cooking;

static void startRest(SafetyHookContext& ctx) {
    auto& bonfire = *reinterpret_cast<Bonfire*>(ctx.esi);
    if (bonfire.clientSide || !GetGameplayPatches(PatchPoint::BonfireRestPrefix)) return;
    auto player = *reinterpret_cast<std::shared_ptr<Player>*>(ctx.eax);
    sdk::Rest rest{bonfire, *player};
    auto slot = ctx.edi / sizeof(HealingPlayerState);
    if (!Decide<sdk::RestPrefix>(PatchPoint::BonfireRestPrefix, rest) || slot >= bonfire.healingPlayers.size() ||
        player->playerIndex != slot || bonfire.healingPlayers[slot].healing) {
        sdk::RestResult result{rest, false};
        Dispatch(PatchPoint::BonfireRestPostfix, result);
        // The fire is already lit, only skip taking the seat and locking movement
        ctx.eip = moduleBaseAddress + 0x102588;
    }
    else ctx.ecx = reinterpret_cast<uintptr_t>(bonfire.healingPlayers.data());
}

static void rested(SafetyHookContext& ctx) {
    auto& bonfire = *reinterpret_cast<Bonfire*>(ctx.esi);
    if (bonfire.clientSide || !GetGameplayPatches(PatchPoint::BonfireRestPostfix)) return;
    auto player = **reinterpret_cast<std::shared_ptr<Player>**>(ctx.ebp + 8);
    sdk::RestResult result{{bonfire, *player}, true};
    Dispatch(PatchPoint::BonfireRestPostfix, result);
}

static void __fastcall cookDetour(Bonfire* bonfire, void*, const std::shared_ptr<Unit>& ingredient, const std::shared_ptr<Player>& player) {
    if (!ingredient || bonfire->clientSide || !HasGameplayPatches(PatchPoint::BonfireCookPrefix, PatchPoint::BonfireCookPostfix))
        return cook(bonfire, ingredient, player);
    auto held = ingredient;
    auto owner = player;
    sdk::Cooked result{*bonfire, *held, owner.get(), ITEMTYPE_UNKNOWN, false};
    {
        PatchScope scope(cooking, result);
        cook(bonfire, held, owner);
    }
    Dispatch(PatchPoint::BonfireCookPostfix, result);
}

static void chooseFood(SafetyHookContext& ctx) {
    if (!cooking || &cooking->bonfire != reinterpret_cast<Bonfire*>(ctx.edx)) return;
    auto& recipe = *reinterpret_cast<FoodToBeCooked*>(ctx.ebp - 0x2C);
    auto food = recipe.itemFood;
    sdk::Cook choice{cooking->bonfire, cooking->ingredient, cooking->player, food};
    Dispatch(PatchPoint::BonfireCookPrefix, choice);
    if (food >= 0 && food < ITEMTYPE_UNKNOWN) recipe.itemFood = food;
    cooking->food = recipe.itemFood;
    cooking->queued = true;
}

static void InitBonfirePatches() {
    static SafetyHookMid seatHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x10241C), startRest);
    static SafetyHookMid seatedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x102511), rested);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x102760), cookDetour, reinterpret_cast<void**>(&cook));
    static SafetyHookMid chickenHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x10297E), chooseFood);
    static SafetyHookMid foodHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x102BF4), chooseFood);
}
SDK_REGISTER(InitBonfirePatches);
