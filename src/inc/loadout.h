#pragma once
#include <Acolyte/playerclass.h>

extern thread_local bool restoringLoadout;
bool CollectStartingEntity(Level* level, const std::shared_ptr<Entity>& entity);
void ApplyStartingLoadout(Player& player);
void ApplyStartingStatTrees(Player& player);
StartingItem* FindCollectedItem(Inventory* inventory, Item* item);
std::shared_ptr<Item> PickUpItem(Inventory& inventory, std::shared_ptr<Item> item, bool quiet, bool effect, int x, int y);
bool EquipItem(Inventory& inventory, std::shared_ptr<Item> item);
bool RestoreCursedEquipment(Inventory& inventory, std::shared_ptr<Item> item);
