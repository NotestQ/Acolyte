#pragma once
#include <Acolyte/exports.h>
#include <Vagante/items.h>
#include <optional>
#include <sigslot/signal.hpp>

enum class ItemPlacement { Inventory, QuickSlot, Equipped, StartingWeapon };

struct StartingAttribute {
    AttributeType type;
    float value;
};

struct StartingItem {
    ItemType type;
    int count = 1;
    ItemPlacement placement = ItemPlacement::Inventory;
    bool cursed = false;
    bool permanentCursed = false;
    bool artifact = false;
    std::vector<StartingAttribute> attributes;
    bool absoluteCursed = false;
    // Vagante has already rolled this item's name, attributes and charges
    std::shared_ptr<Item> generated;

    ACOLYTE_API static StartingItem From(std::shared_ptr<Item> item, ItemPlacement placement = ItemPlacement::Inventory);
};

struct StartingSkill {
    SkillType type;
    std::optional<int> charges; // -1 for unlimited
    bool selected = false;
};

struct UnarmedWeapon {
    std::string attackScript;
    std::string properties;
};

struct StartingLoadout {
    std::vector<StartingItem> items;
    std::vector<StartingSkill> skills;
    std::optional<UnarmedWeapon> unarmedWeapon;
};

namespace sdk::Item {
    ACOLYTE_API std::shared_ptr<::Item> Create(Level* level, float x, float y, ItemType type, int count = 1);
    ACOLYTE_API void AddAttribute(::Item& item, AttributeType type, float value);
    // If equipping is denied the item stays in the inventory, Give returns false
    ACOLYTE_API bool Give(::Player& player, std::shared_ptr<::Item> item, ItemPlacement placement = ItemPlacement::Inventory);
    ACOLYTE_API bool Give(::Player& player, const StartingItem& item);
}

namespace sdk::Player {
    // Runs once for a new character, after the background's OnStartingLoadout
    ACOLYTE_API extern sigslot::signal<::Player&, StartingLoadout&> OnStartingLoadout;
    // Uses the existing skill if the player has already learned it
    ACOLYTE_API Skill* Teach(::Player& player, StartingSkill skill);
}
