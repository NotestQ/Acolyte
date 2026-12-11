#include <gameplay_patches.h>
#include <Vagante/game.h>
#include <Acolyte/utils.h>
#include <sdk_registry.h>
#include <random>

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
    if (game->clientSide || !HasGameplayPatches(PatchPoint::RunNextLevelPrefix, PatchPoint::RunNextLevelPostfix))
        return loadNext(game, existing);
    Transition next{game};
    {
        PatchScope scope(transition, next);
        loadNext(game, existing);
    }
    if (next.proposed && game->currLevel) {
        sdk::Arrived result{*game, *game->currLevel};
        Dispatch(PatchPoint::RunNextLevelPostfix, result);
    }
}

static void setDestination(GameEngine& game, LevelKind kind) {
    game.intermission = kind == LevelKind::Camp;
    // A camp still needs the selected branch or boss room for the exit on its far side
    if (game.intermission) return;
    game.goToTutorial = kind == LevelKind::Tutorial;
    game.goToBranch = kind == LevelKind::Branch;
    game.goToArena = kind == LevelKind::Arena;
    game.goToFinalFight = kind == LevelKind::FinalFight;
}

static void routeDestination(SafetyHookContext& ctx, GameEngine& game, LevelKind kind) {
    setDestination(game, kind);
    if (kind == LevelKind::Camp) {
        ctx.eax = reinterpret_cast<uintptr_t>(game.currLevel);
        ctx.eip = moduleBaseAddress + 0x1C35B3;
    }
    else ctx.eip = moduleBaseAddress + (kind == LevelKind::Tutorial ? 0x1C3C50 : 0x1C38FB);
}

template<LevelKind proposed>
static void destination(SafetyHookContext& ctx) {
    auto game = reinterpret_cast<GameEngine*>(ctx.edi);
    if (!transition || transition->game != game || transition->proposed) return;
    if (proposed == LevelKind::Camp && !game->intermission) return;
    transition->proposed = true;
    auto original = proposed;
    if (proposed == LevelKind::Floor) {
        if (game->goToBranch) original = LevelKind::Branch;
        else if (game->goToArena) original = LevelKind::Arena;
        else if (game->goToFinalFight) original = LevelKind::FinalFight;
    }
    auto kind = original;
    Room* room = nullptr;
    sdk::Destination next{*game, kind, game->floorIndex, room};
    Dispatch(PatchPoint::RunNextLevelPrefix, next);
    if (kind == original) return;
    if (kind == LevelKind::CustomWorld) {
        if (room) {
            ctx.ecx = reinterpret_cast<uintptr_t>(room);
            ctx.eip = moduleBaseAddress + 0x1C3532;
        }
    }
    else routeDestination(ctx, *game, kind);
}

static void SelectCustomRoom(SafetyHookContext& ctx, uintptr_t& roomAddress) {
    auto game = reinterpret_cast<GameEngine*>(ctx.edi);
    if (!transition || transition->game != game || transition->proposed) return;
    transition->proposed = true;
    auto kind = LevelKind::CustomWorld;
    auto room = reinterpret_cast<Room*>(roomAddress);
    sdk::Destination next{*game, kind, game->floorIndex, room};
    Dispatch(PatchPoint::RunNextLevelPrefix, next);
    if (kind == LevelKind::CustomWorld) {
        if (room) roomAddress = reinterpret_cast<uintptr_t>(room);
    }
    else routeDestination(ctx, *game, kind);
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
    if (level.clientSide || !HasGameplayPatches(PatchPoint::SpawnBudgetPrefix, PatchPoint::SpawnBudgetPostfix)) return;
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
    std::vector<double> weights;
    for (auto& enemy : candidates) weights.push_back(enemy.weight);
    auto& rng = *reinterpret_cast<std::mt19937*>(moduleBaseAddress + 0x780C00);
    std::discrete_distribution<size_t> pickEnemy(weights.begin(), weights.end());
    type = candidates[pickEnemy(rng)].type;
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
    static SafetyHookMid campHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C35A6), destination<LevelKind::Camp>);
    static SafetyHookMid tutorialHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C3C50), destination<LevelKind::Tutorial>);
    static SafetyHookMid floorHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C38FB), destination<LevelKind::Floor>);
    static SafetyHookMid roomHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C34CF), [](SafetyHookContext& ctx) {
        SelectCustomRoom(ctx, ctx.edx);
    });
    static SafetyHookMid firstRoomHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1C3532), [](SafetyHookContext& ctx) {
        SelectCustomRoom(ctx, ctx.ecx);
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
