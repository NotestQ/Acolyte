#include <gameplay_patches.h>
#include <loadout.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <session_data.h>

using sdk::EquipSlot;
using sdk::detail::PatchPoint;
using UseItemAtFn = void(__thiscall*)(Inventory*, int, int, bool, bool);
using CycleFn = void(__thiscall*)(Inventory*);
using ParseItemsFn = bool(__thiscall*)(Client*, Message&);
static UseItemAtFn useItemAt;
static CycleFn cycleMelee, cycleRanged;
static ParseItemsFn parseItems;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

struct EquipAttempt {
    Inventory& inventory;
    std::shared_ptr<Player> player;
    std::shared_ptr<Item> item, outgoing;
    EquipSlot slot{};
    bool allowed = false;
    bool overrideCurse = false;
    bool denied = false;
};

static thread_local EquipAttempt* activeEquip;
static thread_local bool receivingItems;
static thread_local Item* forcedReplay;
static thread_local Item* restoringItem;

static std::shared_ptr<Item> Equipped(Inventory& inventory, EquipSlot slot) {
    if (slot == EquipSlot::Melee) return inventory.currMeleeItem;
    if (slot == EquipSlot::Ranged) return inventory.currRangeItem;
    return inventory.equipment[size_t(slot)];
}

static bool BeginEquip(EquipAttempt& equip, std::shared_ptr<Item> item, EquipSlot slot) {
    equip.player = equip.inventory.player.lock();
    if (!item || !equip.player) return true;
    equip.item = item;
    equip.slot = slot;
    equip.outgoing = Equipped(equip.inventory, slot);
    equip.allowed = !equip.outgoing || !equip.outgoing->cursed;
    if (item.get() == restoringItem) {
        equip.overrideCurse = true;
        return true;
    }
    if (receivingItems) {
        equip.overrideCurse = forcedReplay == item.get();
        forcedReplay = nullptr;
        return true;
    }
    sdk::PatchDecision decision;
    sdk::EquipPrefix prefix{{equip.inventory, *equip.player, *item, equip.outgoing.get(), slot, equip.allowed}, decision};
    Dispatch(PatchPoint::EquipPrefix, prefix);
    if (decision.Result() != sdk::Vote::Default) {
        equip.overrideCurse = decision.Allowed(equip.allowed);
        equip.denied = !equip.overrideCurse;
    }
    if (Equipped(equip.inventory, slot) != equip.outgoing) equip.denied = true;
    return !equip.denied;
}

static void EndEquip(EquipAttempt& equip) {
    if (!equip.item || receivingItems) return;
    sdk::EquipPostfix postfix{{equip.inventory, *equip.player, *equip.item, equip.outgoing.get(), equip.slot, equip.allowed},
        !equip.denied && Equipped(equip.inventory, equip.slot) == equip.item};
    Dispatch(PatchPoint::EquipPostfix, postfix);
}

static void inventoryEquipPrefix(SafetyHookContext& ctx) {
    if (!activeEquip) return;
    // useItemAt has ruled out consumables, targeted use and unequipping at this point
    auto& item = *reinterpret_cast<std::shared_ptr<Item>*>(ctx.ebp - 0x94);
    auto& inventory = activeEquip->inventory;
    EquipSlot slot;
    if ((item->itemType > ITEMTYPE_MELEE_WEAPON_START && item->itemType < ITEMTYPE_MELEE_WEAPON_END) ||
        item->itemType == ITEMTYPE_UNARMED_DUMMY) slot = EquipSlot::Melee;
    else if ((item->itemType > ITEMTYPE_RANGED_WEAPON_START && item->itemType < ITEMTYPE_RANGED_WEAPON_END) ||
        (item->itemType > ITEMTYPE_THROWABLE_START && item->itemType < ITEMTYPE_THROWABLE_END)) slot = EquipSlot::Ranged;
    else {
        if (item->equipSlot > unsigned(EquipSlot::Feet) || item->equipSlot >= inventory.equipment.size()) {
            ctx.eip = moduleBaseAddress + 0x20CB26;
            return;
        }
        slot = static_cast<EquipSlot>(item->equipSlot);
        if (slot == EquipSlot::RingOne && inventory.equipment[4] && inventory.equipment.size() > 5 && !inventory.equipment[5])
            slot = EquipSlot::RingTwo;
    }
    if (!BeginEquip(*activeEquip, item, slot)) ctx.eip = moduleBaseAddress + 0x20CB26;
}

static void __fastcall useItemAtDetour(Inventory* inventory, void*, int x, int y, bool useOnInventory, bool noEffects) {
    if (!restoringItem && !(receivingItems && forcedReplay) && !HasGameplayPatches(PatchPoint::EquipPrefix, PatchPoint::EquipPostfix))
        return useItemAt(inventory, x, y, useOnInventory, noEffects);
    EquipAttempt equip{*inventory};
    {
        PatchScope scope(activeEquip, equip);
        useItemAt(inventory, x, y, useOnInventory, noEffects);
    }
    EndEquip(equip);
}

bool RestoreCursedEquipment(Inventory& inventory, std::shared_ptr<Item> item) {
    if (!item) return false;
    PatchScope scope(restoringItem, *item);
    return EquipItem(inventory, item);
}

static void Cycle(Inventory* inventory, EquipSlot slot, CycleFn original) {
    if (!HasGameplayPatches(PatchPoint::EquipPrefix, PatchPoint::EquipPostfix)) return original(inventory);
    bool melee = slot == EquipSlot::Melee;
    auto& items = melee ? inventory->meleeWeapons : inventory->rangedWeapons;
    if (items.size() <= 1) return original(inventory);
    auto index = melee ? inventory->currMeleeWeaponIndex : inventory->currRangeWeaponIndex;
    index = (index + 1) % items.size();
    auto item = items[index].item.lock();
    if (melee && items.size() > 2 && item == inventory->unarmedItem)
        item = items[(index + 1) % items.size()].item.lock();
    EquipAttempt equip{*inventory};
    {
        PatchScope scope(activeEquip, equip);
        if (BeginEquip(equip, item, slot)) original(inventory);
    }
    EndEquip(equip);
}

static void __fastcall cycleMeleeDetour(Inventory* inventory, void*) { Cycle(inventory, EquipSlot::Melee, cycleMelee); }
static void __fastcall cycleRangedDetour(Inventory* inventory, void*) { Cycle(inventory, EquipSlot::Ranged, cycleRanged); }

static bool __fastcall parseItemsDetour(Client* client, void*, Message& message) {
    bool previous = receivingItems;
    auto previousForce = forcedReplay;
    forcedReplay = nullptr;
    receivingItems = true;
    bool result = parseItems(client, message);
    receivingItems = previous;
    forcedReplay = previousForce;
    if (result) ReadSessionData(*client, message);
    return result;
}

static bool OverrideCurse(uintptr_t outgoing) {
    return activeEquip && activeEquip->overrideCurse && activeEquip->outgoing.get() == reinterpret_cast<Item*>(outgoing);
}

static void armorCurse(SafetyHookContext& ctx) {
    if (OverrideCurse(ctx.edx)) ctx.ecx &= ~0xffu;
}
static void meleeCurse(SafetyHookContext& ctx) {
    if (OverrideCurse(ctx.ecx)) ctx.eip = moduleBaseAddress + 0x210F0A;
}
static void rangedCurse(SafetyHookContext& ctx) {
    if (OverrideCurse(ctx.ecx)) ctx.eip = moduleBaseAddress + 0x2113EE;
}
static void cycleMeleeCurse(SafetyHookContext& ctx) {
    if (OverrideCurse(ctx.ecx)) ctx.eip = moduleBaseAddress + 0x20F4C9;
}
static void cycleRangedCurse(SafetyHookContext& ctx) {
    if (OverrideCurse(ctx.ebx)) ctx.eip = moduleBaseAddress + 0x20F895;
}
static void sendEquipEvent(SafetyHookContext& ctx) {
    if (!activeEquip || !activeEquip->overrideCurse || activeEquip->allowed) return;
    if (Equipped(activeEquip->inventory, activeEquip->slot) == activeEquip->item) {
        // Equip events normally leave targetItem empty, use the item's own ID to tell the client to skip the curse check
        auto& event = *reinterpret_cast<NetItemEvent*>(ctx.ebp - 0x50);
        event.targetItem = activeEquip->item;
    }
}
static void receiveEquipEvent(SafetyHookContext& ctx) {
    auto item = reinterpret_cast<Item*>(ctx.edi);
    int targetId = *reinterpret_cast<int*>(ctx.ebp - 0x60);
    forcedReplay = targetId >= 0 && item->netId == targetId ? item : nullptr;
}

static void InitEquipPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20B950), useItemAtDetour, reinterpret_cast<void**>(&useItemAt));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20F440), cycleMeleeDetour, reinterpret_cast<void**>(&cycleMelee));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20F810), cycleRangedDetour, reinterpret_cast<void**>(&cycleRanged));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x158320), parseItemsDetour, reinterpret_cast<void**>(&parseItems));
    static SafetyHookMid equipHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20BFBC), inventoryEquipPrefix);
    static SafetyHookMid eventHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20C87B), sendEquipEvent);
    static SafetyHookMid receivedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15869A), receiveEquipEvent);
    static SafetyHookMid armorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20C0F6), armorCurse);
    static SafetyHookMid meleeHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x210EFD), meleeCurse);
    static SafetyHookMid rangedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2113E1), rangedCurse);
    static SafetyHookMid cycleLeftHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20F4BD), cycleMeleeCurse);
    static SafetyHookMid cycleRightHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20F888), cycleRangedCurse);
}
SDK_REGISTER(InitEquipPatches);
