#include <Acolyte/extradata.h>
#include <Acolyte/item.h>
#include <Acolyte/patches.h>
#include <Acolyte/utils.h>
#include <Vagante/save.h>
#include <loadout.h>
#include <sdk_registry.h>
#include <array>

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

namespace {
    struct AbsoluteCurse {
        int slot = -1;
    };
}

static sdk::ExtraData::Attachment<AbsoluteCurse, Item> FindCurse(Item& item) {
    if (item.droppable) return {};
    return sdk::ExtraData::Find<AbsoluteCurse>(&item);
}

bool sdk::Item::HasAbsoluteCurse(::Item& item) {
    return bool(FindCurse(item));
}

void sdk::Item::SetAbsoluteCurse(::Item& item) {
    using SetCursed = ::Item*(__thiscall*)(::Item*, bool, bool);
    reinterpret_cast<SetCursed>(moduleBaseAddress + 0x231010)(&item, true, true);
    if (!item.cursed || !item.permanentCursed) return;
    sdk::ExtraData::Attach<AbsoluteCurse>(&item);
    item.droppable = false;
}

[[acolyte::patch(Item::SetCursed, Prefix)]]
static void keepCurse(Item& item, bool cursed, bool permanent, sdk::PatchDecision& decision) {
    if ((!cursed || !permanent) && sdk::Item::HasAbsoluteCurse(item)) decision.ForceDeny();
}

[[acolyte::patch(Inventory::Stack, Prefix)]]
static void keepSeparate(Item& incoming, Item& stack, sdk::PatchDecision& decision) {
    if (sdk::Item::HasAbsoluteCurse(incoming) || sdk::Item::HasAbsoluteCurse(stack)) decision.ForceDeny();
}

[[acolyte::patch(Inventory::Drop, Prefix)]]
static void keepItem(Item& item, sdk::PatchDecision& decision) {
    if (sdk::Item::HasAbsoluteCurse(item)) decision.ForceDeny();
}

static void rememberSlot(std::shared_ptr<Item>& item, int slot) {
    if (!item) return;
    auto curse = FindCurse(*item);
    if (curse) curse->slot = slot;
}

[[acolyte::patch(Player::ChangeForm, Prefix)]]
static void playerToSkeleton(Player& player, sdk::PlayerForm to) {
    if (to != sdk::PlayerForm::Skeleton) return;
    auto& inventory = player.inventory;
    // Save the slots here, unequipAll also runs when saving reconnect data
    for (int i = 0; i < int(inventory.equipment.size()); i++) rememberSlot(inventory.equipment[i], i);
    rememberSlot(inventory.currMeleeItem, int(sdk::EquipSlot::Melee));
    rememberSlot(inventory.currRangeItem, int(sdk::EquipSlot::Ranged));
}

[[acolyte::patch(Player::ChangeForm, Postfix)]]
static void skeletonToPlayer(Player& player, sdk::PlayerForm to) {
    auto& inventory = player.inventory;
    if (to != sdk::PlayerForm::Living || !inventory.items) return;
    // The player might have moved their rings, equip them in their original slot order
    std::array<std::shared_ptr<Item>, int(sdk::EquipSlot::Ranged) + 1> equipped{};
    for (int x = 0; x < 7; x++) {
        for (int y = 0; y < 5; y++) {
            auto& item = inventory.items[x][y];
            if (!item) continue;
            auto curse = FindCurse(*item);
            if (curse && curse->slot >= 0 && curse->slot < int(equipped.size())) equipped[curse->slot] = item;
        }
    }
    for (auto& item : equipped) {
        if (!item) continue;
        auto curse = FindCurse(*item);
        if (curse && RestoreCursedEquipment(inventory, item)) curse->slot = -1;
    }
}

// Leave the low two bytes for wand charges. In the high two bytes, 1 is cursed and 2 onwards is the slot to restore
static uint packCurse(Item& item) {
    auto curse = FindCurse(item);
    return curse ? uint(curse->slot + 2) << 16 : 0;
}

static void unpackCurse(Item& item, uint charges) {
    int value = charges >> 16;
    if (value < 1 || value > int(sdk::EquipSlot::Ranged) + 2) return;
    auto curse = FindCurse(item);
    if (!curse) curse = sdk::ExtraData::Attach<AbsoluteCurse>(&item);
    item.droppable = false;
    curse->slot = value - 2;
}

static void writeItemState(SafetyHookContext& ctx) {
    ctx.ecx |= packCurse(*reinterpret_cast<Item*>(ctx.esi));
}

static void readItemState(SafetyHookContext& ctx) {
    unpackCurse(*reinterpret_cast<Item*>(ctx.esi), reinterpret_cast<EntityState*>(ctx.ecx)->flags4);
}

static void saveItem(SafetyHookContext& ctx) {
    ctx.eax |= packCurse(*reinterpret_cast<Item*>(ctx.ecx));
}

static void loadItem(SafetyHookContext& ctx) {
    unpackCurse(*reinterpret_cast<Item*>(ctx.ecx), reinterpret_cast<ItemData*>(ctx.ebx)->wandCharges);
}

static void InitAbsoluteCurses() {
    static SafetyHookMid writeHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x229ED2), writeItemState);
    static SafetyHookMid readHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x229F52), readItemState);
    static SafetyHookMid saveHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D09AB), saveItem);
    static SafetyHookMid loadHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D2672), loadItem);
}
SDK_REGISTER(InitAbsoluteCurses);
