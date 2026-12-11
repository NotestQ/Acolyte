#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Acolyte/logger.h>
#include <Acolyte/player.h>
#include <Vagante/entities.h>
#include <sdk_registry.h>
#include <gameplay_patches.h>
#include <safetyhook.hpp>

#include <Acolyte/item.h>

static Logger playerLogger("Acolyte");
static const uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

void addPlayerDetour(SafetyHookContext& ctx) {
	// EBP - 0x14 is the stored shared_ptr<Player>, ESP is already too late when our hook runs
	std::shared_ptr<Player>& player = *reinterpret_cast<std::shared_ptr<Player>*>(ctx.ebp + -0x14);

	sdk::Player::OnPlayerAdded(player);
}
void addRandomPlayerDetour(SafetyHookContext& ctx) {
	// initializePlayer already destroyed its argument, use the local shared_ptr instead
	std::shared_ptr<Player>& player = *reinterpret_cast<std::shared_ptr<Player>*>(ctx.ebp - 0x28);

	sdk::Player::OnPlayerAdded(player);
}

void addNetworkedPlayerDetour(SafetyHookContext& ctx) {
	// Same here, the copy passed to initializePlayer is no longer alive
	std::shared_ptr<Player>& player = *reinterpret_cast<std::shared_ptr<Player>*>(ctx.ebp - 0x48);

	sdk::Player::OnPlayerAdded(player);
}

void setLevelDetour(SafetyHookContext& ctx) {
	Player& player = *reinterpret_cast<Player*>(ctx.ebx);

	sdk::Player::OnLevelSet(player);
}

void removeSkeletonSkillDetour(SafetyHookContext& ctx) {
	Player* player = reinterpret_cast<Player*>(ctx.esi);
	// swapPlayerToSkeleton adds it last, the class might already have its own
	for (int i = static_cast<int>(player->skills.size()) - 1; i >= 0; i--) {
		if (player->skills[i]->skillType != THROW_BONE) continue;
		ctx.edi = i;
		ctx.eip = moduleBaseAddress + 0x2FD1E7;
		return;
	}
}

sdk::Player::UpdateStatsFn pOriginalUpdateStats = nullptr;
void __fastcall updateStatsDetour(::Player* playerThis, void*, bool param_1, bool clientOverride) {
	using sdk::detail::PatchPoint;
	if (!HasGameplayPatches(PatchPoint::RecalculateStatsPrefix, PatchPoint::RecalculateStatsPostfix))
		return pOriginalUpdateStats(playerThis, NULL, param_1, clientOverride);
	sdk::StatsUpdate update{*playerThis};
	Dispatch(PatchPoint::RecalculateStatsPrefix, update);
	pOriginalUpdateStats(playerThis, NULL, param_1, clientOverride);
	Dispatch(PatchPoint::RecalculateStatsPostfix, update);
}

namespace sdk::Player {
	UpdateStatsFn UpdateStats = nullptr;

	AddNewSkillFn AddNewSkill = nullptr;
	SetCurrSkillFn SetCurrSkill = nullptr;
	SkillConstructorFn SkillConstructor = nullptr;

	sigslot::signal<std::shared_ptr<::Player>&> OnPlayerAdded;
	sigslot::signal<::Player&> OnLevelSet;

	void InitPlayer() {
		playerLogger.LogDebug("Initializing Player system...");
		
		UpdateStats = reinterpret_cast<UpdateStatsFn>(moduleBaseAddress + 0x2CB380);

		AddNewSkill = reinterpret_cast<AddNewSkillFn>(moduleBaseAddress + 0x2FD0D0);
		SetCurrSkill = reinterpret_cast<SetCurrSkillFn>(moduleBaseAddress + 0x3018A0);
		SkillConstructor = reinterpret_cast<SkillConstructorFn>(moduleBaseAddress + 0x38B150);

		static SafetyHookMid addPlayerHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x30873B), addPlayerDetour); // After line 149
		static SafetyHookMid addRandomPlayerHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x308a44), addRandomPlayerDetour); // After line 218
		static SafetyHookMid addNetworkedPlayerHook = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x1573f2), addNetworkedPlayerDetour); // After line 2027
		static SafetyHookMid setLevelHookRet1 = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x2C7EA8), setLevelDetour); // After line 1276
		static SafetyHookMid setLevelHookRet2 = safetyhook::create_mid(reinterpret_cast<void*>(moduleBaseAddress + 0x2C7ED0), setLevelDetour); // After line 1279
		static SafetyHookMid removeSkeletonSkillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2FD1B6), removeSkeletonSkillDetour);
		
		Utils::CreateHook(reinterpret_cast<void**>(UpdateStats), &updateStatsDetour, reinterpret_cast<void**>(&pOriginalUpdateStats));
		
		playerLogger.LogDebug("Player system initialized!");
	}

	SDK_REGISTER(InitPlayer);
}
