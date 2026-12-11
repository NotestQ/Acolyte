#include <Acolyte/logger.h>
#include <Acolyte/item.h>
#include <sdk_registry.h>
#include <Windows.h>

static Logger itemLogger("Acolyte");
static const uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

namespace sdk::Item {
	WeaponSetLevelFn WeaponSetLevel = nullptr;
	WeaponConstructorFn WeaponConstructor = nullptr;
	EquipWeaponFn EquipWeapon = nullptr;

	void InitItem() {
		itemLogger.LogDebug("Initializing Item system...");

		WeaponConstructor = reinterpret_cast<WeaponConstructorFn>(moduleBaseAddress + 0x3EEA10);
		WeaponSetLevel = reinterpret_cast<WeaponSetLevelFn>(moduleBaseAddress + 0x3EF770);
		EquipWeapon = reinterpret_cast<EquipWeaponFn>(moduleBaseAddress + 0x2FCBF0);

		itemLogger.LogDebug("Item system initialized!");
	}
	SDK_REGISTER(InitItem);
}
