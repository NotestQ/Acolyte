#include <gameplay_patches.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <loadout.h>
#include <algorithm>
#include <intrin.h>

using sdk::detail::PatchPoint;
using StartCastFn = void(__thiscall*)(Player*);
// useSkill takes strength in xmm1, rod is on the stack
using UseSkillFn = void(__vectorcall*)(Player*, void*, float, float, bool);
using SpellStepFn = void(__thiscall*)(SpellEntity*);
using ImpactFn = void(__thiscall*)(Projectile*, const std::shared_ptr<Entity>&);
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static auto GetCurrentSkill = reinterpret_cast<Skill*(__thiscall*)(Player*)>(moduleBaseAddress + 0x2D7050);
AddEntityFn AddEntity = reinterpret_cast<AddEntityFn>(moduleBaseAddress + 0x24AFC0);
static StartCastFn startCast;
static UseSkillFn useSkill;
static SpellStepFn step;
static AddEntityFn pOriginalAddEntity;
static ImpactFn impact;

struct ActiveCast {
    Player* player = nullptr;
    SkillType equippedType, type;
    std::optional<int> cooldown;
    std::optional<unsigned> recovery;
};
static thread_local ActiveCast* currentCast;

static void __fastcall startCastDetour(Player* player, void*) {
    if (player->clientSide || !HasGameplayPatches(sdk::Player::StartCast))
        return startCast(player);
    sdk::CastAttempt cast{*player};
    bool allowed = Decide<sdk::CastPrefix>(PatchPoint::StartCastPrefix, cast);
    if (allowed) startCast(player);
    sdk::CastFinished result{cast, !allowed};
    Dispatch(PatchPoint::StartCastPostfix, result);
}

static void __vectorcall useSkillDetour(Player* player, void*, float, float strength, bool rod) {
    ActiveCast active{};
    ScopedValue scope(currentCast, &active);
    if (player->clientSide ||
        (!HasGameplayPatches(sdk::Player::UseSkill) &&
         !HasGameplayPatches(sdk::Player::SkillCooldown) &&
         !HasGameplayPatches(sdk::Player::CastRecovery)))
        return useSkill(player, nullptr, 0, strength, rod);
    auto skill = GetCurrentSkill(player);
    if (!skill) return useSkill(player, nullptr, 0, strength, rod);
    auto original = skill->skillType;
    auto type = original;
    sdk::SkillUse cast{*player, *skill, type, strength, rod};
    bool allowed = Decide<sdk::UseSkillPrefix>(PatchPoint::UseSkillPrefix, cast);
    // Don't spend a charge on the new skill if a patch changed currSkill
    if (player->currSkill >= player->skills.size() || player->skills[player->currSkill] != skill) allowed = false;
    // These IDs have no case in Player::useSkill
    if (type == NUM_SKILL_TYPES || type == HOLY_INVULNERABILITY || type == ICE_SPIRE || type == FLARE_NOVA || type > DOG_WHISTLE)
        type = original;
    if (allowed) {
        active.player = player;
        active.equippedType = skill->skillType;
        active.type = type == original ? active.equippedType : type;
        useSkill(player, nullptr, 0, strength, rod);
        type = active.type;
        sdk::CastTiming timing{*player, type, active.equippedType};
        if (active.cooldown) {
            sdk::SkillCooldownSet result{timing, *active.cooldown};
            Dispatch(PatchPoint::SkillCooldownPostfix, result);
        }
        if (active.recovery) {
            sdk::CastRecoverySet result{timing, *active.recovery};
            Dispatch(PatchPoint::CastRecoveryPostfix, result);
        }
    }
    sdk::UseSkillPostfix result{*player, type, strength, !allowed, rod};
    Dispatch(PatchPoint::UseSkillPostfix, result);
}

static void chooseSkill(SafetyHookContext& ctx) {
    // Change the switch in useSkill. The charge and cooldown still belong to the equipped skill
    if (currentCast && currentCast->player) {
        if (currentCast->type == currentCast->equippedType) currentCast->type = static_cast<SkillType>(ctx.eax);
        currentCast->equippedType = static_cast<SkillType>(ctx.eax);
        ctx.eax = currentCast->type;
    }
}

static void skillCooldown(SafetyHookContext& ctx) {
    if (!currentCast || !currentCast->player || !HasGameplayPatches(sdk::Player::SkillCooldown)) return;
    auto& player = *currentCast->player;
    int frames = int(ctx.eax);
    sdk::SkillCooldown cooldown{{player, currentCast->type, currentCast->equippedType}, frames};
    Dispatch(PatchPoint::SkillCooldownPrefix, cooldown);
    // A prefix can remove the skill before useSkill writes its timer
    if (!std::ranges::contains(player.skills, reinterpret_cast<Skill*>(ctx.edi))) {
        ctx.eip = moduleBaseAddress + 0x2D853D;
        return;
    }
    ctx.eax = (std::max)(0, frames);
    currentCast->cooldown = int(ctx.eax);
}

static void castRecovery(SafetyHookContext& ctx) {
    if (!currentCast || !currentCast->player || !HasGameplayPatches(sdk::Player::CastRecovery)) return;
    unsigned frames = ctx.eax;
    sdk::CastRecovery recovery{{*currentCast->player, currentCast->type, currentCast->equippedType}, frames};
    Dispatch(PatchPoint::CastRecoveryPrefix, recovery);
    ctx.eax = frames;
    currentCast->recovery = frames;
}

static void __fastcall stepDetour(SpellEntity* spell, void*) {
    if (spell->clientSide) return step(spell);
    ScopedValue healing(healingSource, spell);
    bool first = !spell->frameCounter && HasGameplayPatches(sdk::SpellEntity::FirstStep);
    bool each = HasGameplayPatches(sdk::SpellEntity::Step);
    if (!first && !each) return step(spell);
    auto caster = spell->caster;
    sdk::SpellStep event{*spell, spell->spellType, caster.get()};
    if (first) Dispatch(PatchPoint::FirstStepPrefix, event);
    if (each) Dispatch(PatchPoint::StepPrefix, event);
    step(spell);
    if (each) Dispatch(PatchPoint::StepPostfix, event);
    if (first) Dispatch(PatchPoint::FirstStepPostfix, event);
}

static void __fastcall addEntityDetour(Level* level, void*, const std::shared_ptr<Entity>& entity) {
    if (CollectStartingEntity(level, entity)) return;
    if (DropMonsterItem(level, entity, uintptr_t(_ReturnAddress()), pOriginalAddEntity)) return;
    if (!entity || entity->type != TYPE_PROJECTILE || level->clientSide ||
        !HasGameplayPatches(sdk::Projectile::Spawn))
        return pOriginalAddEntity(level, entity);
    auto projectile = std::static_pointer_cast<Projectile>(entity);
    sdk::ProjectileSpawn spawn{*projectile, projectile->projectileType, *level};
    Dispatch(PatchPoint::SpawnPrefix, spawn);
    pOriginalAddEntity(level, projectile);
    Dispatch(PatchPoint::SpawnPostfix, spawn);
}

static void __fastcall impactDetour(Projectile* projectile, void*, const std::shared_ptr<Entity>& target) {
    if (!target || projectile->clientSide || !HasGameplayPatches(sdk::Projectile::Impact))
        return impact(projectile, target);
    auto other = target;
    auto original = other;
    sdk::ImpactTarget hit{*projectile, projectile->projectileType, other};
    bool allowed = Decide<sdk::ImpactPrefix>(PatchPoint::ImpactPrefix, hit);
    if (other != original && (!other || other.get() == projectile || other->die || other->level != projectile->level))
        other = original;
    if (allowed) impact(projectile, other);
    sdk::ProjectileImpactResult result{{*projectile, hit.type, *other}, !allowed};
    Dispatch(PatchPoint::ImpactPostfix, result);
}

static void InitSpellPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D19B0), startCastDetour, reinterpret_cast<void**>(&startCast));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D7080), useSkillDetour, reinterpret_cast<void**>(&useSkill));
    static SafetyHookMid skillHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D729D), chooseSkill);
    static SafetyHookMid cooldownHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D84D8), skillCooldown);
    static SafetyHookMid recoveryHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D8540), castRecovery);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x397AE0), stepDetour, reinterpret_cast<void**>(&step));
    Utils::CreateHook(reinterpret_cast<void*>(AddEntity), addEntityDetour, reinterpret_cast<void**>(&pOriginalAddEntity));
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x325140), impactDetour, reinterpret_cast<void**>(&impact));
}
SDK_REGISTER(InitSpellPatches);
