#include <gameplay_patches.h>
#include <Vagante/game.h>
#include <Acolyte/utils.h>
#include <random_pool.h>
#include <sdk_registry.h>
#include <cmath>

using sdk::detail::PatchPoint;
using sdk::LevelKind;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static void(__thiscall* loadNext)(GameEngine*, Level*);

struct Transition {
    GameEngine* game;
    bool proposed;
};
static thread_local Transition* transition;

static void __fastcall nextLevel(GameEngine* game, void*, Level* existing) {
    if (game->clientSide || !HasGameplayPatches(sdk::Run::NextLevel))
        return loadNext(game, existing);
    Transition next{game};
    {
        ScopedValue scope(transition, &next);
        loadNext(game, existing);
    }
    if (next.proposed && game->currLevel) {
        sdk::Arrived result{*game, *game->currLevel};
        Dispatch(PatchPoint::RunNextLevelPostfix, result);
    }
}

static void routeDestination(SafetyHookContext& ctx, GameEngine& game, LevelKind kind) {
    game.intermission = kind == LevelKind::Camp;
    if (game.intermission) {
        // Keep the branch or boss room for the exit on the other side of camp
        ctx.eax = reinterpret_cast<uintptr_t>(game.currLevel);
        ctx.eip = moduleBaseAddress + 0x1C35B3;
        return;
    }
    game.goToTutorial = kind == LevelKind::Tutorial;
    game.goToBranch = kind == LevelKind::Branch;
    game.goToArena = kind == LevelKind::Arena;
    game.goToFinalFight = kind == LevelKind::FinalFight;
    ctx.eip = moduleBaseAddress + (game.goToTutorial ? 0x1C3C50 : 0x1C38FB);
}

static void destination(SafetyHookContext& ctx, LevelKind original, uintptr_t* roomAddress = nullptr) {
    auto game = reinterpret_cast<GameEngine*>(ctx.edi);
    if (!transition || transition->game != game || transition->proposed) return;
    if (original == LevelKind::Camp && !game->intermission) return;
    transition->proposed = true;
    if (original == LevelKind::Floor) {
        if (game->goToBranch) original = LevelKind::Branch;
        else if (game->goToArena) original = LevelKind::Arena;
        else if (game->goToFinalFight) original = LevelKind::FinalFight;
    }
    auto kind = original;
    Room* room = roomAddress ? reinterpret_cast<Room*>(*roomAddress) : nullptr;
    sdk::Destination next{*game, kind, game->floorIndex, room};
    Dispatch(PatchPoint::RunNextLevelPrefix, next);
    if (kind == LevelKind::CustomWorld) {
        if (!room) return;
        if (roomAddress) *roomAddress = reinterpret_cast<uintptr_t>(room);
        else {
            ctx.ecx = reinterpret_cast<uintptr_t>(room);
            ctx.eip = moduleBaseAddress + 0x1C3532;
        }
    }
    else if (kind != original) routeDestination(ctx, *game, kind);
}

template<sdk::Ending ending, uintptr_t skip>
static void endingProposed(SafetyHookContext& ctx) {
    auto& game = *reinterpret_cast<GameEngine*>(ctx.ebx);
    sdk::RunEnding event{game, ending};
    if (!Decide<sdk::EndingPrefix>(PatchPoint::RunEndPrefix, event)) {
        sdk::RunEnded result{event, false};
        Dispatch(PatchPoint::RunEndPostfix, result);
        ctx.eip = moduleBaseAddress + skip;
    }
}

template<sdk::Ending ending, uintptr_t next>
static void endingCommitted(SafetyHookContext& ctx) {
    auto& game = *reinterpret_cast<GameEngine*>(ctx.ebx);
    if (ending == sdk::Ending::Victory) game.gameComplete = true;
    else game.gameOver = true;
    sdk::RunEnded result{{game, ending}, true};
    Dispatch(PatchPoint::RunEndPostfix, result);
    ctx.eip = moduleBaseAddress + next;
}

static void spawnBudget(SafetyHookContext& ctx) {
    auto& level = *reinterpret_cast<Level*>(ctx.ebx);
    if (level.clientSide || !HasGameplayPatches(sdk::Spawn::Budget)) return;
    auto& native = *reinterpret_cast<float*>(ctx.ebp - 0x24);
    auto value = native;
    sdk::SpawnBudget budget{level, value};
    Dispatch(PatchPoint::SpawnBudgetPrefix, budget);
    if (std::isfinite(value)) native = (std::max)(0.f, value);
}

static void budgetSpent(SafetyHookContext& ctx) {
    if (!GetGameplayPatches(PatchPoint::SpawnBudgetPostfix)) return;
    auto level = *reinterpret_cast<Level**>(ctx.ebp + 8);
    if (level->clientSide) return;
    sdk::SpentBudget result{*level, *reinterpret_cast<float*>(ctx.ebp - 0x24), *reinterpret_cast<float*>(ctx.ebp - 0x20)};
    Dispatch(PatchPoint::SpawnBudgetPostfix, result);
}

static void spawnEnemy(SafetyHookContext& ctx) {
    auto& level = *reinterpret_cast<Level*>(ctx.ebx);
    if (level.clientSide || !GetGameplayPatches(PatchPoint::SpawnEnemyPrefix)) return;
    auto& type = *reinterpret_cast<EntityType*>(ctx.ebp - 0x10);
    // The game has already picked a monster for this tile and biome
    std::vector<sdk::WeightedEnemy> candidates{{type, 1}};
    sdk::SpawnPool pool{level, int(ctx.edi), int(ctx.esi), candidates};
    Dispatch(PatchPoint::SpawnEnemyPrefix, pool);
    std::erase_if(candidates, [](auto& enemy) {
        return enemy.type <= TYPE_ENEMY_BEGIN || enemy.type >= TYPE_BOSS_GOBLIN || enemy.weight <= 0 || !std::isfinite(enemy.weight);
    });
    if (candidates.empty()) {
        sdk::SpawnedEnemy result{level, nullptr, type};
        Dispatch(PatchPoint::SpawnEnemyPostfix, result);
        ctx.eip = moduleBaseAddress + 0x28DEE7;
        return;
    }
    if (candidates.size() == 1) {
        type = candidates.front().type;
        return;
    }
    type = candidates[PickWeighted(candidates)].type;
}

static void spawnedEnemy(SafetyHookContext& ctx) {
    auto& level = *reinterpret_cast<Level*>(ctx.ebx);
    if (level.clientSide || !GetGameplayPatches(PatchPoint::SpawnEnemyPostfix)) return;
    auto& entity = *reinterpret_cast<std::shared_ptr<Entity>*>(ctx.ebp - 0x8C);
    sdk::SpawnedEnemy result{level, entity.get(), *reinterpret_cast<EntityType*>(ctx.ebp - 0x10)};
    Dispatch(PatchPoint::SpawnEnemyPostfix, result);
}

static void InitRunPatches() {
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C23B0), nextLevel, reinterpret_cast<void**>(&loadNext));
    static SafetyHookMid campHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C35A6), [](SafetyHookContext& ctx) {
        destination(ctx, LevelKind::Camp);
    });
    static SafetyHookMid tutorialHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C3C50), [](SafetyHookContext& ctx) {
        destination(ctx, LevelKind::Tutorial);
    });
    static SafetyHookMid floorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C38FB), [](SafetyHookContext& ctx) {
        destination(ctx, LevelKind::Floor);
    });
    static SafetyHookMid roomHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C34CF), [](SafetyHookContext& ctx) {
        destination(ctx, LevelKind::CustomWorld, &ctx.edx);
    });
    static SafetyHookMid firstRoomHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C3532), [](SafetyHookContext& ctx) {
        destination(ctx, LevelKind::CustomWorld, &ctx.ecx);
    });
    static SafetyHookMid victoryHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C5BAD), endingProposed<sdk::Ending::Victory, 0x1C5CB9>);
    static SafetyHookMid defeatHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C7EBA), endingProposed<sdk::Ending::Defeat, 0x1C813A>);
    static SafetyHookMid wonHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C5C41), endingCommitted<sdk::Ending::Victory, 0x1C5C48>);
    static SafetyHookMid lostHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C7EC7), endingCommitted<sdk::Ending::Defeat, 0x1C7ECE>);
    static SafetyHookMid budgetHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x28DA2C), spawnBudget);
    static SafetyHookMid usedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x28DF0E), budgetSpent);
    static SafetyHookMid enemyHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x28E5EC), spawnEnemy);
    static SafetyHookMid spawnedHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x28E603), spawnedEnemy);
}
SDK_REGISTER(InitRunPatches);
