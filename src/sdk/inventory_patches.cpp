#include <gameplay_patches.h>
#include <loadout.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <algorithm>
#include <intrin.h>

using sdk::detail::PatchPoint;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static bool(__thiscall* stackItem)(Inventory*, std::shared_ptr<Item>, bool, bool);

struct StackAttempt {
    Inventory& inventory;
    std::shared_ptr<Item> incoming, stack;
};
static thread_local StackAttempt* merging;
static thread_local StackAttempt* pickup;

static bool(__thiscall* pickUp)(Inventory*, std::shared_ptr<Item>, bool, bool, int, int);
using ItemPtr = std::shared_ptr<Item>;
static ItemPtr*(__thiscall* dropAt)(Inventory*, ItemPtr*, int, int, bool, bool);
static ItemPtr*(__thiscall* dropOne)(Inventory*, ItemPtr*, ItemPtr);

std::shared_ptr<Item> PickUpItem(Inventory& inventory, std::shared_ptr<Item> item, bool quiet, bool effect, int x, int y) {
    if (!item) return {};
    if (FindCollectedItem(&inventory, item.get())) return item;
    auto original = item->count;
    auto quantity = original;
    sdk::PickUp options{inventory, *item, quantity, quiet, effect, x, y};
    bool allowed = item->clientSide || Decide<sdk::PickUpPrefix>(PatchPoint::InventoryPickUpPrefix, options);
    bool changeCount = quantity != original && item->stackable && quantity > 0;
    auto previous = item->count;
    if (!changeCount) quantity = previous;
    StackAttempt attempt{inventory, item};
    bool picked = false;
    if (allowed) {
        if (changeCount) item->count = quantity;
        PatchScope scope(pickup, attempt);
        picked = pickUp(&inventory, item, quiet, effect, x, y);
        if (!picked && changeCount && item->count == quantity) item->count = previous;
    }
    std::shared_ptr<Item> received;
    if (picked) received = attempt.stack ? attempt.stack : item;
    if (!item->clientSide) {
        sdk::TransferResult result{{inventory, *item, quantity}, picked, received.get()};
        Dispatch(PatchPoint::InventoryPickUpPostfix, result);
    }
    return received;
}

static bool __fastcall pickUpDetour(Inventory* inventory, void*, ItemPtr item, bool quiet, bool effect, int x, int y) {
    return bool(PickUpItem(*inventory, item, quiet, effect, x, y));
}

static void dropped(sdk::InventoryTransfer& transfer, ItemPtr& item) {
    sdk::TransferResult result{transfer, bool(item), item.get()};
    Dispatch(PatchPoint::InventoryDropPostfix, result);
}

static ItemPtr* __fastcall dropAtDetour(Inventory* inventory, void*, ItemPtr* out, int x, int y, bool wholeStack, bool sendEvent) {
    // dropDecrement calls dropItemAt for the last item, it already ran the drop prefix before unequipping it
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == moduleBaseAddress + 0x20E7E4 ||
        !inventory->items || x < 0 || x >= 7 || y < 0 || y >= 5 || !inventory->items[x][y])
        return dropAt(inventory, out, x, y, wholeStack, sendEvent);

    auto item = inventory->items[x][y];
    if (item->clientSide) return dropAt(inventory, out, x, y, wholeStack, sendEvent);
    sdk::InventoryTransfer transfer{*inventory, *item, wholeStack ? item->count : 1u};
    if (Decide<sdk::TransferPrefix>(PatchPoint::InventoryDropPrefix, transfer) && inventory->items && item == inventory->items[x][y])
        dropAt(inventory, out, x, y, wholeStack, sendEvent);
    else std::construct_at(out);
    dropped(transfer, *out);
    return out;
}

static ItemPtr* __fastcall dropOneDetour(Inventory* inventory, void*, ItemPtr* out, ItemPtr item) {
    if (!item) return std::construct_at(out);
    sdk::InventoryTransfer transfer{*inventory, *item, 1};
    if (Decide<sdk::TransferPrefix>(PatchPoint::InventoryDropPrefix, transfer)) dropOne(inventory, out, item);
    else std::construct_at(out);
    dropped(transfer, *out);
    return out;
}

static bool __fastcall stackDetour(Inventory* inventory, void*, std::shared_ptr<Item> item, bool quiet, bool animate) {
    StackAttempt attempt{*inventory, item};
    bool merged;
    {
        PatchScope scope(merging, attempt);
        merged = stackItem(inventory, item, quiet, animate);
    }
    if (attempt.stack) {
        if (merged && pickup && &pickup->inventory == inventory && pickup->incoming == item) pickup->stack = attempt.stack;
        sdk::StackResult result{*inventory, *item, *attempt.stack, merged};
        Dispatch(PatchPoint::InventoryStackPostfix, result);
    }
    return merged;
}

static void chooseStack(SafetyHookContext& ctx) {
    auto& attempt = *merging;
    auto& inventory = attempt.inventory;
    auto& incoming = *attempt.incoming;
    for (int x = 0; x < 7; ++x) {
        for (int y = 0; y < 5; ++y) {
            auto item = inventory.items[x][y];
            if (!item || item == attempt.incoming || !item->stackable) continue;
            bool same = item->itemType == incoming.itemType;
            sdk::PatchDecision decision;
            sdk::StackCheck check{inventory, incoming, *item, same, decision};
            Dispatch(PatchPoint::InventoryStackPrefix, check);
            if (!decision.Allowed(same) || item != inventory.items[x][y] ||
                incoming.count > UINT_MAX - item->count) continue;
            attempt.stack = item;
            ctx.eax |= 1;
            return;
        }
    }
    // doStackItem calls Item::pickUp before looking for the destination a second time
    ctx.eip = moduleBaseAddress + 0x20964F;
}

static void matchStack(SafetyHookContext& ctx) {
    ctx.eip = moduleBaseAddress + (merging->stack.get() == reinterpret_cast<Item*>(ctx.ecx) ? 0x209763 : 0x209749);
}

static int spend(Player& player, Item* item, Skill* skill, sdk::SpendReason why) {
    int amount = 1;
    sdk::SpendCost cost{player, item, skill, why, amount};
    Dispatch(PatchPoint::PlayerSpendPrefix, cost);
    // A patch can spend from the same stack or skill, check what's left after it returns
    amount = (std::max)(0, amount);
    if (why == sdk::SpendReason::Key) return (std::min)(amount, 1);
    if (skill) return (std::min)(amount, (std::max)(skill->charges, 0));
    return (std::min)(uint(amount), item->count);
}

static void spent(Player& player, Item* item, Skill* skill, sdk::SpendReason why, int amount) {
    sdk::Spent result{player, item, skill, why, amount};
    Dispatch(PatchPoint::PlayerSpendPostfix, result);
}

static void spellCost(SafetyHookContext& ctx) {
    auto& player = *reinterpret_cast<Player*>(ctx.ebx);
    auto skill = reinterpret_cast<Skill*>(ctx.edi);
    int amount = spend(player, nullptr, skill, sdk::SpendReason::Cast);
    skill->charges -= amount;
    spent(player, nullptr, skill, sdk::SpendReason::Cast, amount);
    ctx.eip += 6; // Skip the original charge decrement
}

static void ammoCost(SafetyHookContext& ctx) {
    auto& inventory = *reinterpret_cast<Inventory*>(ctx.esi);
    auto player = inventory.player.lock();
    if (!player) return;
    auto item = *reinterpret_cast<std::shared_ptr<Item>*>(ctx.ebp - 0x24);
    auto weapon = player->currWeapon;
    auto projectile = weapon ? weapon->currProjectile : nullptr;
    if (projectile && !weapon->clientSide) {
        sdk::ProjectileItem source{*weapon, *item, *projectile};
        Dispatch(PatchPoint::WeaponProjectileSourcePrefix, source);
    }
    int amount = spend(*player, item.get(), nullptr, sdk::SpendReason::Ammo);
    item->count -= amount;
    spent(*player, item.get(), nullptr, sdk::SpendReason::Ammo, amount);
    if (projectile && !weapon->clientSide) {
        sdk::ProjectileItem source{*weapon, *item, *projectile};
        Dispatch(PatchPoint::WeaponProjectileSourcePostfix, source);
    }
    int x = *reinterpret_cast<int*>(ctx.ebp - 0x18);
    int y = *reinterpret_cast<int*>(ctx.ebp - 0x14);
    bool remove = !item->count && inventory.items && inventory.items[x][y] == item;
    ctx.eip = moduleBaseAddress + (remove ? 0x21215E : 0x21226C);
}

static void keyCost(SafetyHookContext& ctx) {
    auto& inventory = *reinterpret_cast<Inventory*>(ctx.ebx);
    auto player = inventory.player.lock();
    if (!player) return;
    auto item = inventory.items[ctx.esi][ctx.eax];
    int amount = spend(*player, item.get(), nullptr, sdk::SpendReason::Key);
    if (!inventory.items || inventory.items[ctx.esi][ctx.eax] != item) amount = 0;
    if (amount) {
        using DestroySlot = void(__thiscall*)(Inventory*, int, int);
        reinterpret_cast<DestroySlot>(moduleBaseAddress + 0x214260)(&inventory, ctx.esi, ctx.eax);
    }
    spent(*player, item.get(), nullptr, sdk::SpendReason::Key, amount);
    ctx.eip = moduleBaseAddress + 0x300724;
}

static bool(__thiscall* useItem)(Item*, std::shared_ptr<Item>);

static bool __fastcall useItemDetour(Item* item, void*, std::shared_ptr<Item> target) {
    auto player = item->holder.lock();
    if (!player || item->clientSide) return useItem(item, target);
    HealingSource healing(item);
    auto original = target;
    sdk::ItemUse use{*player, *item, target};
    bool allowed = Decide<sdk::ItemUsePrefix>(PatchPoint::PlayerUseItemPrefix, use);
    if (target && target != original && (target.get() == item || target->holder.lock() != player || target->die))
        target = original;
    bool used = allowed && useItem(item, target);
    sdk::ItemUsed result{*player, *item, target.get(), used};
    Dispatch(PatchPoint::PlayerUseItemPostfix, result);
    return used;
}

static void SpendItem(SafetyHookContext& ctx, uintptr_t itemAddress) {
    auto& item = *reinterpret_cast<Item*>(itemAddress);
    auto& source = *reinterpret_cast<Item*>(ctx.esi);
    auto player = source.holder.lock();
    if (!player || source.clientSide) return;
    int amount = spend(*player, &item, nullptr, sdk::SpendReason::UseItem);
    item.count -= amount;
    ctx.eax = item.count;
    spent(*player, &item, nullptr, sdk::SpendReason::UseItem, amount);
    ctx.eip += 7; // Skip the decrement and the write to item.count
}

static void useKey(SafetyHookContext& ctx) {
    auto& player = *reinterpret_cast<Player*>(ctx.edi);
    auto target = *reinterpret_cast<std::shared_ptr<Entity>*>(ctx.ebp - 0x6C);
    if (player.clientSide || !target) return;
    sdk::KeyUse use{player, *target};
    if (!Decide<sdk::KeyUsePrefix>(PatchPoint::PlayerUseKeyPrefix, use)) {
        sdk::KeyUsed result{use, false};
        Dispatch(PatchPoint::PlayerUseKeyPostfix, result);
        ctx.eip = moduleBaseAddress + 0x2EAA25;
    }
}

static void usedKey(SafetyHookContext& ctx) {
    using RemoveBossKeyFn = void(__thiscall*)(Player*);
    auto removeBossKey = reinterpret_cast<RemoveBossKeyFn>(moduleBaseAddress + 0x3006F0);
    removeBossKey(reinterpret_cast<Player*>(ctx.edi));
    ctx.eip = moduleBaseAddress + 0x2EAA25;
    auto& player = *reinterpret_cast<Player*>(ctx.edi);
    auto target = *reinterpret_cast<std::shared_ptr<Entity>*>(ctx.ebp - 0x6C);
    if (player.clientSide || !target) return;
    sdk::KeyUsed result{{player, *target}, true};
    Dispatch(PatchPoint::PlayerUseKeyPostfix, result);
}

static void InitInventoryPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x209CC0), pickUpDetour, reinterpret_cast<void**>(&pickUp));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20DC70), dropAtDetour, reinterpret_cast<void**>(&dropAt));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20E4C0), dropOneDetour, reinterpret_cast<void**>(&dropOne));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x223D10), useItemDetour, reinterpret_cast<void**>(&useItem));
    static SafetyHookMid useHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x226792), [](SafetyHookContext& ctx) {
        SpendItem(ctx, ctx.esi);
    });
    static SafetyHookMid targetHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2242ED), [](SafetyHookContext& ctx) {
        SpendItem(ctx, ctx.ecx);
    });
    static SafetyHookMid target2Hook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x22579F), [](SafetyHookContext& ctx) {
        SpendItem(ctx, ctx.ecx);
    });
    static SafetyHookMid openingHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2EA99F), useKey);
    static SafetyHookMid openedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2EAA20), usedKey);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2095A0), stackDetour, reinterpret_cast<void**>(&stackItem));
    static SafetyHookMid chooseHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2096A6), chooseStack);
    static SafetyHookMid matchHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20973B), matchStack);
    static SafetyHookMid spellHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D84A6), spellCost);
    static SafetyHookMid ammoHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x212139), ammoCost);
    static SafetyHookMid keyHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x300728), keyCost);
}
SDK_REGISTER(InitInventoryPatches);
