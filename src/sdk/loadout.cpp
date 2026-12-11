#include <loadout.h>
#include <extra_storage.h>
#include <game_memory.h>
#include <gameplay_patches.h>
#include <charconv>
#include <Acolyte/background.h>
#include <Acolyte/extradata.h>
#include <Acolyte/item.h>
#include <Acolyte/logger.h>
#include <Acolyte/player.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static std::unordered_map<int, StartingLoadout> loadouts;
sigslot::signal<Player&, StartingLoadout&> sdk::Player::OnStartingLoadout;

namespace {
    struct PlayerLoadout {
        StartingLoadout starting;
    };
}

using SetStartingItemsFn = void(__cdecl*)(std::shared_ptr<Player>);
using EquipItemFn = void(__thiscall*)(Inventory*, std::shared_ptr<Item>, bool);
using SetStartingWeaponFn = void(__thiscall*)(Inventory*, std::shared_ptr<Item>, bool, bool);
using UpdateSkillTextFn = void(__thiscall*)(Skill*);
static SetStartingItemsFn pOriginalSetStartingItems;
static SetStartingItemsFn pOriginalRandomizeStartingItems;
static EquipItemFn pOriginalEquipItem;
static SetStartingWeaponFn pOriginalSetStartingWeapon;
static UpdateSkillTextFn UpdateSkillText;
thread_local bool restoringLoadout;

struct CollectedLoadout {
    Player& player;
    StartingLoadout& loadout;
};
static thread_local CollectedLoadout* collecting;

StartingItem StartingItem::From(std::shared_ptr<Item> item, ItemPlacement placement) {
    if (!item) return {ITEMTYPE_UNKNOWN, 0};
    StartingItem entry{item->itemType, int(item->count), placement, item->cursed, item->permanentCursed, item->artifact};
    entry.absoluteCursed = sdk::Item::HasAbsoluteCurse(*item);
    entry.generated = std::move(item);
    return entry;
}

static bool HasLoadout(Player& player) {
    if (loadouts.contains(player.playerClass) || sdk::Player::OnStartingLoadout.slot_count()) return true;
    auto bg = sdk::Background::GetByIndex(player.background.type);
    return bg && (*bg)->OnStartingLoadout.slot_count();
}

static void Collect(std::shared_ptr<Player> player, SetStartingItemsFn original, bool first) {
    if (restoringLoadout || !HasLoadout(*player)) return original(player);
    auto state = sdk::ExtraData::Attach<PlayerLoadout>(player.get());
    if (first) {
        auto found = loadouts.find(player->playerClass);
        state->starting = found == loadouts.end() ? StartingLoadout{} : found->second;
    }
    auto firstItem = state->starting.items.size();
    {
        CollectedLoadout current{*player, state->starting};
        PatchScope scope(collecting, current);
        original(player);
    }
    for (size_t i = firstItem; i < state->starting.items.size(); ++i) {
        auto& entry = state->starting.items[i];
        entry = StartingItem::From(entry.generated, entry.placement);
    }
}

static void __cdecl setStartingItemsDetour(std::shared_ptr<Player> player) {
    Collect(player, pOriginalSetStartingItems, true);
}

static void __cdecl randomizeStartingItemsDetour(std::shared_ptr<Player> player) {
    Collect(player, pOriginalRandomizeStartingItems, false);
}

bool CollectStartingEntity(Level* level, const std::shared_ptr<Entity>& entity) {
    if (!collecting || level != collecting->player.level || !entity || entity->type != TYPE_ITEM) return false;
    auto item = std::static_pointer_cast<Item>(entity);
    collecting->loadout.items.push_back(StartingItem::From(item));
    return true;
}

StartingItem* FindCollectedItem(Inventory* inventory, Item* item) {
    if (!collecting || !item || &collecting->player.inventory != inventory) return nullptr;
    for (auto& entry : collecting->loadout.items)
        if (entry.generated.get() == item) return &entry;
    return nullptr;
}

static void __fastcall equipItemDetour(Inventory* inventory, void*, std::shared_ptr<Item> item, bool quiet) {
    if (auto entry = FindCollectedItem(inventory, item.get())) entry->placement = ItemPlacement::Equipped;
    else pOriginalEquipItem(inventory, item, quiet);
}

static void __fastcall setStartingWeaponDetour(Inventory* inventory, void*, std::shared_ptr<Item> item, bool selected, bool quiet) {
    if (auto entry = FindCollectedItem(inventory, item.get())) entry->placement = ItemPlacement::StartingWeapon;
    else pOriginalSetStartingWeapon(inventory, item, selected, quiet);
}

std::shared_ptr<Item> sdk::Item::Create(Level* level, float x, float y, ItemType type, int count) {
    if (!level || count < 1 || type < 0 || type >= ITEMTYPE_UNKNOWN) return {};
    // Item::Item takes x and y in xmm2 and xmm3
    using Constructor = ::Item*(__vectorcall*)(::Item*, void*, float, float, float, float, Level*, ItemType, int);
    auto ctor = reinterpret_cast<Constructor>(moduleBaseAddress + 0x216000);
    auto item = ConstructGameObject<::Item>(moduleBaseAddress, ctor, nullptr, 0.f, 0.f, x, y, level, type, count);
    return std::shared_ptr<::Item>(item, [](::Item* object) {
        reinterpret_cast<void(__thiscall*)(::Item*, uint)>(moduleBaseAddress + 0x215FD0)(object, 1);
    });
}

void sdk::Item::AddAttribute(::Item& item, AttributeType type, float value) {
    if (type < 0 || type >= NUM_ATTRIBUTE_TYPES) return;
    using Constructor = ItemAttribute*(__vectorcall*)(ItemAttribute*, void*, float, float, float, AttributeType);
    auto ctor = reinterpret_cast<Constructor>(moduleBaseAddress + 0x235FB0);
    auto attribute = ConstructGameObject<ItemAttribute>(moduleBaseAddress, ctor, nullptr, 0.f, 0.f, value, type);
    reinterpret_cast<::Item*(__thiscall*)(::Item*, ItemAttribute*)>(moduleBaseAddress + 0x2234C0)(&item, attribute);
}

bool EquipItem(Inventory& inventory, std::shared_ptr<Item> item) {
    using IsEquipped = bool(__thiscall*)(Inventory*, std::shared_ptr<Item>);
    reinterpret_cast<EquipItemFn>(moduleBaseAddress + 0x20A9A0)(&inventory, item, true);
    return reinterpret_cast<IsEquipped>(moduleBaseAddress + 0x2130C0)(&inventory, item);
}

static std::shared_ptr<Item> PrepareStartingItem(Player& player, const StartingItem& entry) {
    if (entry.count < 1) return {};
    auto item = entry.generated;
    if (!item || item->itemType != entry.type)
        item = sdk::Item::Create(player.level, player.x, player.y, entry.type, entry.count);
    if (!item || (item->level && item->level != player.level) || (entry.count > 1 && !item->stackable)) return {};
    if (item == entry.generated && !item->holder.expired()) return {};
    if (entry.placement == ItemPlacement::Equipped && !item->equipable) return {};
    for (auto& attribute : entry.attributes) sdk::Item::AddAttribute(*item, attribute.type, attribute.value);
    item->count = entry.count;
    item->artifact = entry.artifact;
    if (!sdk::Item::HasAbsoluteCurse(*item)) {
        item->cursed = entry.cursed || entry.permanentCursed;
        item->permanentCursed = entry.permanentCursed;
        if (entry.absoluteCursed) sdk::Item::SetAbsoluteCurse(*item);
    }
    return item;
}

bool sdk::Item::Give(::Player& player, std::shared_ptr<::Item> item, ItemPlacement placement) {
    return Give(player, StartingItem::From(std::move(item), placement));
}

bool sdk::Item::Give(::Player& player, const StartingItem& entry) {
    auto& inventory = player.inventory;
    if (!player.level || !inventory.items) return false;
    auto item = PrepareStartingItem(player, entry);
    if (!item) return false;
    using AddEntity = void(__thiscall*)(Level*, const std::shared_ptr<Entity>&);
    auto entities = player.level->entities;
    if (!entities || item != entry.generated || std::find(entities->begin(), entities->end(), item) == entities->end())
        reinterpret_cast<AddEntity>(moduleBaseAddress + 0x24AFC0)(player.level, item);
    if (entry.placement == ItemPlacement::StartingWeapon) {
        pOriginalSetStartingWeapon(&inventory, item, false, true);
        return true;
    }
    item = PickUpItem(inventory, item, true, false, -1, -1);
    if (!item) return false;
    if (entry.placement == ItemPlacement::Inventory) return true;
    if (entry.placement == ItemPlacement::Equipped) return EquipItem(inventory, item);
    if (entry.placement == ItemPlacement::QuickSlot) {
        using QuickSlot = void(__thiscall*)(::Inventory*, std::shared_ptr<::Item>);
        using IsSlotted = bool(__thiscall*)(::Inventory*, std::shared_ptr<::Item>);
        auto slotted = reinterpret_cast<IsSlotted>(moduleBaseAddress + 0x213140);
        if (!slotted(&inventory, item))
            reinterpret_cast<QuickSlot>(moduleBaseAddress + 0x213260)(&inventory, item);
        return slotted(&inventory, item);
    }
    return false;
}

Skill* sdk::Player::Teach(::Player& player, StartingSkill entry) {
    if (entry.type == NUM_SKILL_TYPES || entry.type > DOG_WHISTLE || (entry.charges && *entry.charges < -1)) return nullptr;
    Skill* skill = nullptr;
    size_t index = 0;
    for (; index < player.skills.size(); ++index) {
        if (player.skills[index] && player.skills[index]->skillType == entry.type) {
            skill = player.skills[index];
            break;
        }
    }
    if (!skill) {
        skill = ConstructGameObject<Skill>(moduleBaseAddress, SkillConstructor, nullptr, entry.type);
        AddNewSkill(&player, nullptr, skill, false);
    }
    if (entry.charges) {
        skill->baseMaxCharges = skill->charges = *entry.charges;
        UpdateSkillText(skill);
    }
    if (entry.selected) SetCurrSkill(&player, nullptr, static_cast<uint>(index), false);
    return skill;
}

static StartingLoadout* GetLoadout(Player& player) {
    auto state = sdk::ExtraData::Find<PlayerLoadout>(&player);
    if (state) return &state->starting;
    auto found = loadouts.find(player.playerClass);
    return found == loadouts.end() ? nullptr : &found->second;
}

static void unarmedWeaponDetour(SafetyHookContext& ctx) {
    auto loadout = GetLoadout(*reinterpret_cast<Player*>(ctx.ebx));
    if (!loadout || !loadout->unarmedWeapon) return;
    // setLevel creates the unarmed weapon again on every floor
    auto& weapon = *loadout->unarmedWeapon;
    ctx.edx = reinterpret_cast<uintptr_t>(weapon.attackScript.c_str());
    *reinterpret_cast<const char**>(ctx.esp) = weapon.properties.c_str();
}

static std::optional<int> GetStartingCharges(Player& player, Skill& skill) {
    auto loadout = GetLoadout(player);
    if (!loadout) return {};
    std::optional<int> charges;
    for (auto& entry : loadout->skills)
        if (entry.type == skill.skillType && entry.charges && *entry.charges >= -1) charges = entry.charges;
    return charges;
}

static void RestoreMaxCharges(Player& player, Skill& skill) {
    auto charges = GetStartingCharges(player, skill);
    if (!charges) return;
    // Saves only keep the charges left and the spell level
    if (*charges == -1) {
        skill.baseMaxCharges = -1;
    } else {
        int chargesPerLevel[] = {0, 5, 3, 2, 1};
        int bonus = skill.spellTier > 0 && skill.spellTier <= 4 ? chargesPerLevel[skill.spellTier] : 0;
        long long maximum = *charges + static_cast<long long>(bonus) * skill.m_level;
        skill.baseMaxCharges = static_cast<int>((std::min<long long>)(maximum, INT_MAX));
    }
    UpdateSkillText(&skill);
}

static void loadSkillDetour(SafetyHookContext& ctx) {
    auto player = *reinterpret_cast<Player**>(ctx.ebp + 8);
    RestoreMaxCharges(*player, *reinterpret_cast<Skill*>(ctx.esi));
}

static void reconnectSkillDetour(SafetyHookContext& ctx) {
    RestoreMaxCharges(*reinterpret_cast<Player*>(ctx.edi), *reinterpret_cast<Skill*>(ctx.esi));
}

static void bookChargesDetour(SafetyHookContext& ctx) {
    auto skill = reinterpret_cast<Skill*>(ctx.ecx);
    if (skill->baseMaxCharges == -1 && GetStartingCharges(*reinterpret_cast<Player*>(ctx.edi), *skill) == -1) ctx.edx = 0;
}

static void clientBookChargesDetour(SafetyHookContext& ctx) {
    auto skill = reinterpret_cast<Skill*>(ctx.ecx);
    auto player = *reinterpret_cast<Player**>(ctx.ebp - 0x10);
    if (skill->baseMaxCharges == -1 && GetStartingCharges(*player, *skill) == -1) ctx.edx = 0;
}

sdk::PlayerClass::ModdedClass* sdk::PlayerClass::ModdedClass::SetLoadout(StartingLoadout loadout) {
    for (auto& item : loadout.items) {
        if (item.generated) {
            static Logger logger("Acolyte");
            logger.LogError(name + ": SetLoadout can't share a live item between players, use OnStartingLoadout for StartingItem::From");
            return nullptr;
        }
    }
    loadouts[index] = std::move(loadout);
    return this;
}

void ApplyStartingLoadout(Player& player) {
    if (restoringLoadout) return;
    ApplyStartingStatTrees(player);
    auto state = sdk::ExtraData::Find<PlayerLoadout>(&player);
    if (!state) return;
    auto& loadout = state->starting;
    if (player.playerClass == CLASS_MAGE) {
        loadout.skills.insert(loadout.skills.begin(), {{FROST_NOVA}, {ELEC_LANCE}});
    }
    if (player.background.type == BG_GOD_LIGHT) loadout.skills.push_back({HEAL});
    auto bg = sdk::Background::GetByIndex(player.background.type);
    if (bg) (*bg)->OnStartingLoadout(player, loadout);
    sdk::Player::OnStartingLoadout(player, loadout);
    for (auto& entry : loadout.items) sdk::Item::Give(player, entry);
    for (auto& skill : loadout.skills) sdk::Player::Teach(player, skill);
    loadout.items.clear();
}

static void flailBackgroundDetour(SafetyHookContext& ctx) {
    if (!collecting) return;
    for (auto& item : collecting->loadout.items)
        if (item.type > ITEMTYPE_RANGED_WEAPON_START && item.type < ITEMTYPE_RANGED_WEAPON_END) {
            ctx.eip = moduleBaseAddress + 0x30BE87;
            return;
        }
}

static void startingSkillsDetour(SafetyHookContext& ctx) {
    auto player = reinterpret_cast<Player*>(ctx.edi);
    if (!*reinterpret_cast<bool*>(ctx.ebp + 0x20) && sdk::ExtraData::Find<PlayerLoadout>(player))
        ctx.eip = moduleBaseAddress + 0x309DFC;
}

static std::string writeLoadout(PlayerLoadout& data) {
    sdk::ExtraData::detail::Records values;
    if (auto& weapon = data.starting.unarmedWeapon) {
        values["script"] = weapon->attackScript;
        values["properties"] = weapon->properties;
    }
    for (auto& skill : data.starting.skills)
        if (skill.charges) values[std::to_string(skill.type)] = std::to_string(*skill.charges);
    return sdk::ExtraData::detail::Pack(values);
}

static bool ReadInt(std::string_view text, int& value) {
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

static void readLoadout(PlayerLoadout& data, std::string_view bytes) {
    sdk::ExtraData::detail::Records values;
    if (!sdk::ExtraData::detail::Unpack(bytes, values)) return;
    StartingLoadout loadout;
    if (values.contains("script") && values.contains("properties"))
        loadout.unarmedWeapon = {values["script"], values["properties"]};
    for (auto& [key, value] : values) {
        int type, charges;
        if (!ReadInt(key, type) || type < 0 || type > DOG_WHISTLE) continue;
        if (ReadInt(value, charges) && charges >= -1)
            loadout.skills.push_back({static_cast<SkillType>(type), charges});
    }
    data.starting = std::move(loadout);
    auto owner = sdk::ExtraData::detail::FindOwner(&data, typeid(PlayerLoadout).raw_name());
    auto player = static_cast<Player*>(owner.get());
    if (!player) return;
    for (auto skill : player->skills) {
        if (skill) RestoreMaxCharges(*player, *skill);
    }
    auto weapon = player->unarmedWeapon;
    if (!weapon || !data.starting.unarmedWeapon) return;
    using Initialize = void(__thiscall*)(Weapon*, std::string&);
    auto& unarmed = *data.starting.unarmedWeapon;
    if (!weapon->attackScript || weapon->attackScript->attackScriptName != unarmed.attackScript)
        reinterpret_cast<Initialize>(moduleBaseAddress + 0x3F9A00)(weapon.get(), unarmed.attackScript);
    if (!weapon->weaponProperties || weapon->weaponProperties->weaponName != unarmed.properties)
        reinterpret_cast<Initialize>(moduleBaseAddress + 0x3F9B70)(weapon.get(), unarmed.properties);
}

static void InitLoadouts() {
    UpdateSkillText = reinterpret_cast<UpdateSkillTextFn>(moduleBaseAddress + 0x38EB60);
    sdk::ExtraData::Register<PlayerLoadout>("Acolyte.StartingLoadout", {true, true, nullptr, writeLoadout, readLoadout});
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x30AC30), setStartingItemsDetour, reinterpret_cast<void**>(&pOriginalSetStartingItems));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x30C620), randomizeStartingItemsDetour, reinterpret_cast<void**>(&pOriginalRandomizeStartingItems));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20A9A0), equipItemDetour, reinterpret_cast<void**>(&pOriginalEquipItem));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x20A600), setStartingWeaponDetour, reinterpret_cast<void**>(&pOriginalSetStartingWeapon));
    static SafetyHookMid flailBackgroundHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x30BE4C), flailBackgroundDetour);
    static SafetyHookMid startingSkillsHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x309D67), startingSkillsDetour);
    static SafetyHookMid unarmedWeaponHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2C7008), unarmedWeaponDetour);
    static SafetyHookMid loadSkillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1D2E3E), loadSkillDetour);
    static SafetyHookMid reconnectSkillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2EE084), reconnectSkillDetour);
    static SafetyHookMid bookChargesHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x225717), bookChargesDetour);
    static SafetyHookMid clientBookChargesHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x153B45), clientBookChargesDetour);
}
SDK_REGISTER(InitLoadouts);
