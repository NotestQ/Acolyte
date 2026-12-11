#pragma once
#include <Acolyte/exports.h>
#include <Vagante/items.h>
#include <optional>
#include <type_traits>

namespace sdk {
    // For tagged functions, include Acolyte/patching.cmake and call acolyte_enable_patches(MyMod)
    // Use the names from the matching struct, you only need the parameters you use
    // [[acolyte::patch(Player::ApplyDamage, Prefix, Low)]] static void cap(int& amount) { ... }
    // struct [[acolyte::patch(Player::Hurt)]] MyPatch { static void Postfix(float hpLost) { ... } };
    // In init use sdk::Player::ApplyDamage.Prefix(cap, sdk::Priority::Low), cap takes sdk::ApplyDamagePrefix&
    // High runs first, patches with the same priority follow mod load order
    enum class Priority { High, Normal, Low };
    enum class HitOutcome { NoEffect, Hurt, Blocked, Dodged, Cancelled };
    enum class EquipSlot { Head, Neck, Chest, Hands, RingOne, RingTwo, Feet, Melee, Ranged };
    // Choose keeps the higher value, ForceDeny wins if two mods force opposite results
    enum class Vote { Default, Allow, Deny, ForceAllow, ForceDeny };

    class PatchDecision {
        Vote vote = Vote::Default;
        void Choose(Vote next) { if (next > vote) vote = next; }
    public:
        PatchDecision() = default;
        PatchDecision(const PatchDecision&) = delete;
        PatchDecision& operator=(const PatchDecision&) = delete;
        void Allow() { Choose(Vote::Allow); }
        void Deny() { Choose(Vote::Deny); }
        void ForceAllow() { Choose(Vote::ForceAllow); }
        void ForceDeny() { Choose(Vote::ForceDeny); }
        Vote Result() const { return vote; }
        bool Allowed(bool vanillaAllowed) const {
            if (vote == Vote::Default) return vanillaAllowed;
            return vote == Vote::Allow || vote == Vote::ForceAllow;
        }
    };

    struct PlayerAction {
        ::Player& player;
    };
    struct ActionPrefix : PlayerAction {
        PatchDecision& decision;
    };
    struct ActionResult : PlayerAction {
        bool started;
    };
    enum class PlayerForm { Living, Skeleton, Wraith };
    struct FormChange {
        ::Player& player;
        PlayerForm from;
        PlayerForm to;
    };
    struct Revival {
        ::Player& player;
        bool effects;
    };
    struct RevivePrefix {
        ::Player& player;
        bool& effects;
    };
    struct InventoryTransfer {
        ::Inventory& inventory;
        ::Item& item;
        unsigned quantity;
    };
    struct TransferPrefix : InventoryTransfer {
        PatchDecision& decision;
    };
    struct PickUp {
        ::Inventory& inventory;
        ::Item& item;
        unsigned& quantity;
        bool& quiet;
        bool& effect;
        int& x;
        int& y;
    };
    struct PickUpPrefix : PickUp {
        PatchDecision& decision;
    };
    struct TransferResult : InventoryTransfer {
        bool succeeded;
        ::Item* result; // The dropped item or the stack that received the pickup
    };
    struct CurseChange {
        ::Item& item;
        bool& cursed;
        bool& permanent;
    };
    struct CursePrefix : CurseChange {
        PatchDecision& decision;
    };
    struct CurseResult {
        ::Item& item;
        bool cursed;
        bool permanent;
        bool applied;
    };
    enum class StatusResult { Added, Refreshed, Ignored, Removed, Cancelled };
    struct StatusChange {
        ::Unit& unit;
        StatusEffectType type;
    };
    struct RequestedStatus {
        ::Unit& unit;
        StatusEffectType& type;
    };
    struct RemoveStatusPrefix : RequestedStatus {
        PatchDecision& decision;
    };
    struct StatusApplication : RequestedStatus {
        int& duration;
        float& strength;
        std::shared_ptr<::Entity>& instigator;
    };
    struct ApplyStatusPrefix : StatusApplication {
        PatchDecision& decision;
    };
    struct StatusChanged : StatusChange {
        StatusResult result;
    };

    struct DamageInfo {
        ::Player& player;
        DamageType type;
        bool critical;
        ::Entity* source;
        ::Entity* instigator;
    };

    struct IncomingDamage {
        ::Player& player;
        DamageType& type;
        bool& critical;
        std::shared_ptr<::Entity>& source;
        std::shared_ptr<::Entity>& instigator;
        int& amount;
    };
    struct HurtPrefix : IncomingDamage {
        PatchDecision& decision;
    };
    struct HurtPostfix : DamageInfo {
        HitOutcome outcome;
        float hpLost;
    };
    struct ApplyDamagePrefix : DamageInfo {
        int originalAmount; // What Vagante calculated before the first patch
        int& amount;
    };
    struct ApplyDamagePostfix : DamageInfo {
        int originalAmount;
        int amount;
        float hpLost;
    };
    struct UnitDamageInfo {
        ::Unit& unit;
        DamageType type;
        bool critical;
        ::Entity* source;
        ::Entity* instigator;
    };
    struct IncomingUnitDamage {
        ::Unit& unit;
        DamageType& type;
        bool& critical;
        std::shared_ptr<::Entity>& source;
        std::shared_ptr<::Entity>& instigator;
        int& amount;
    };
    struct UnitHurtPrefix : IncomingUnitDamage {
        PatchDecision& decision;
    };
    struct UnitHurtPostfix : UnitDamageInfo {
        HitOutcome outcome;
        float hpLost;
    };
    struct UnitApplyDamagePrefix : UnitDamageInfo {
        int originalAmount;
        int& amount;
    };
    struct UnitApplyDamagePostfix : UnitDamageInfo {
        int originalAmount;
        int amount;
        float hpLost;
    };
    struct Healing {
        ::Player& player;
        int& amount;
        ::Entity* source;
    };
    struct HealPrefix : Healing {
        PatchDecision& decision;
    };
    struct HealPostfix {
        ::Player& player;
        int amount;
        float hpGained;
        bool cancelled;
        ::Entity* source;
    };
    struct CastAttempt {
        ::Player& player;
    };
    struct CastPrefix : CastAttempt {
        PatchDecision& decision;
    };
    struct CastFinished : CastAttempt {
        bool cancelled;
    };
    struct SkillUse {
        ::Player& player;
        ::Skill& skill;
        SkillType& type;
        float& strength;
        bool& rod;
    };
    struct UseSkillPrefix : SkillUse {
        PatchDecision& decision;
    };
    struct UseSkillPostfix {
        ::Player& player;
        SkillType type;
        float strength;
        bool cancelled;
        bool rod;
    };
    struct CastTiming {
        ::Player& player;
        SkillType type;
        SkillType equippedType;
    };
    struct SkillCooldown : CastTiming {
        int& frames;
    };
    struct SkillCooldownSet : CastTiming {
        int frames;
    };
    struct CastRecovery : CastTiming {
        unsigned& frames;
    };
    struct CastRecoverySet : CastTiming {
        unsigned frames;
    };
    struct StatsUpdate {
        ::Player& player;
    };
    struct SpellStep {
        ::SpellEntity& spell;
        SpellType type;
        ::Unit* caster;
    };
    struct ProjectileSpawn {
        ::Projectile& projectile;
        ProjectileType type;
        ::Level& level;
    };
    struct ProjectileImpact {
        ::Projectile& projectile;
        ProjectileType type;
        ::Entity& target;
    };
    struct ImpactTarget {
        ::Projectile& projectile;
        ProjectileType type;
        std::shared_ptr<::Entity>& target;
    };
    struct ImpactPrefix : ImpactTarget {
        PatchDecision& decision;
    };
    struct ProjectileImpactResult : ProjectileImpact {
        bool cancelled;
    };
    struct EquipInfo {
        ::Inventory& inventory;
        ::Player& player;
        ::Item& item;
        ::Item* outgoing; // Null when the slot is empty
        EquipSlot slot;
        std::optional<bool> vanillaAllowed;
    };
    struct EquipPrefix : EquipInfo {
        PatchDecision& decision;
    };
    struct EquipPostfix : EquipInfo {
        bool equipped;
    };

    enum class SpendReason { Cast, Key, Ammo, UseItem };
    struct StackCheck {
        ::Inventory& inventory;
        ::Item& incoming;
        ::Item& stack;
        bool vanillaAllowed;
        PatchDecision& decision;
    };
    struct StackResult {
        ::Inventory& inventory;
        ::Item& incoming;
        ::Item& stack;
        bool merged;
    };
    struct SpendCost {
        ::Player& player;
        ::Item* item;
        ::Skill* skill;
        SpendReason reason;
        int& amount;
    };
    struct Spent {
        ::Player& player;
        ::Item* item;
        ::Skill* skill;
        SpendReason reason;
        int amount;
    };
    struct ProjectileItem {
        ::Weapon& weapon;
        ::Item& item;
        ::Projectile& projectile;
    };
    struct Attack {
        ::Weapon& weapon;
        ::Unit* wielder;
    };
    struct AttackResult : Attack {
        bool hit;
        float damage;
    };
    struct Scaling {
        ::Monster& monster;
        int players;
        float& health;
        float& damage;
    };
    struct Scaled {
        ::Monster& monster;
        int players;
        float health;
        float damage;
    };
    struct Offering {
        ::Bonfire& bonfire;
        ::Item& item;
        int& value;
    };
    struct OfferingPrefix : Offering {
        PatchDecision& decision;
    };
    struct OfferingResult {
        ::Bonfire& bonfire;
        ::Item& item;
        bool accepted;
    };
    struct LootPool {
        std::vector<::ItemRarity>& candidates;
        std::optional<ItemPoolType> rootPool;
        std::optional<ItemPoolType> pool;
        int itemLevel;
    };
    struct LootRoll {
        ItemType& result;
        std::optional<ItemPoolType> rootPool;
        std::optional<ItemPoolType> pool;
        int itemLevel;
    };
    struct Rest {
        ::Bonfire& bonfire;
        ::Player& player;
    };
    struct RestPrefix : Rest {
        PatchDecision& decision;
    };
    struct RestResult : Rest {
        bool started;
    };
    struct Cook {
        ::Bonfire& bonfire;
        ::Unit& ingredient;
        ::Player* player;
        ItemType& food;
    };
    struct Cooked {
        ::Bonfire& bonfire;
        ::Unit& ingredient;
        ::Player* player;
        ItemType food;
        bool queued;
    };
    struct MonsterDrop {
        ::Monster& monster;
        ::Item* container;
        std::shared_ptr<::Item>& item;
    };
    struct MonsterDropPrefix : MonsterDrop {
        PatchDecision& decision;
    };
    struct DroppedLoot {
        ::Monster& monster;
        ::Item* container;
        ::Item* item;
    };
    struct TargetChoice {
        ::Monster& monster;
        std::shared_ptr<::Unit>& target;
    };
    struct TargetChosen {
        ::Monster& monster;
        ::Unit* target;
    };
    struct ShopPrice {
        ::Shop& shop;
        ::Item& item;
        int originalPrice;
        int& price;
    };
    struct PricedItem {
        ::Shop& shop;
        ::Item& item;
        int originalPrice;
        int price;
    };
    struct Purchase {
        ::Shop& shop;
        ::Item& item;
        int price;
    };
    struct PurchasePrefix : Purchase {
        PatchDecision& decision;
    };
    struct PurchaseResult : Purchase {
        bool bought;
    };
    struct WeightedAffinity {
        AffinityType type;
        float weight;
    };
    struct AffinityPool {
        std::vector<WeightedAffinity>& candidates;
        int& count;
    };
    struct AffinityRoll {
        std::vector<AffinityType>& result;
    };

    struct ItemUse {
        ::Player& player;
        ::Item& item;
        std::shared_ptr<::Item>& target;
    };
    struct ItemUsePrefix : ItemUse {
        PatchDecision& decision;
    };
    struct ItemUsed {
        ::Player& player;
        ::Item& item;
        ::Item* target;
        bool used;
    };
    struct KeyUse {
        ::Player& player;
        ::Entity& target;
    };
    struct KeyUsePrefix : KeyUse {
        PatchDecision& decision;
    };
    struct KeyUsed : KeyUse {
        bool opened;
    };
    struct Death {
        ::Unit& unit;
        ::Entity* source;
        ::Entity* instigator;
    };
    enum class Ending { Defeat, Victory };
    struct RunEnding {
        ::GameEngine& game;
        Ending ending;
    };
    struct EndingPrefix : RunEnding {
        PatchDecision& decision;
    };
    struct RunEnded : RunEnding {
        bool committed;
    };
    enum class LevelKind { Floor, Camp, Branch, Arena, Tutorial, FinalFight, CustomWorld };
    struct Destination {
        ::GameEngine& game;
        LevelKind& kind;
        unsigned& floor;
        ::Room*& room; // The selected room in a custom world
    };
    struct Arrived {
        ::GameEngine& game;
        ::Level& level;
    };
    struct SpawnBudget {
        ::Level& level;
        float& budget;
    };
    struct SpentBudget {
        ::Level& level;
        float budget;
        float spent;
    };
    struct WeightedEnemy {
        EntityType type;
        float weight;
    };
    struct SpawnPool {
        ::Level& level;
        int x;
        int y;
        std::vector<WeightedEnemy>& candidates;
    };
    struct SpawnedEnemy {
        ::Level& level;
        ::Entity* entity;
        EntityType type;
    };
    enum class AdmissionKind { NewPlayer, ReturningPlayer, Spectator };
    struct AdmissionInfo {
        ::Server& server;
        ::ClientConnectionData& connection;
        AdmissionKind kind;
        bool vanillaAllowed;
    };
    struct Admission : AdmissionInfo {
        PatchDecision& decision;
    };
    struct AdmissionResult : AdmissionInfo {
        Vote decision;
        bool admitted;
    };

    namespace detail {
        enum class PatchPoint {
            HurtPrefix, HurtPostfix, ApplyDamagePrefix, ApplyDamagePostfix, EquipPrefix, EquipPostfix,
            UnitHurtPrefix, UnitHurtPostfix, UnitApplyDamagePrefix, UnitApplyDamagePostfix, HealPrefix, HealPostfix,
            StartCastPrefix, StartCastPostfix,
            UseSkillPrefix, UseSkillPostfix,
            RecalculateStatsPrefix, RecalculateStatsPostfix,
            FirstStepPrefix, FirstStepPostfix,
            StepPrefix, StepPostfix,
            SpawnPrefix, SpawnPostfix,
            ImpactPrefix, ImpactPostfix,
            InventoryStackPrefix, InventoryStackPostfix,
            PlayerSpendPrefix, PlayerSpendPostfix,
            WeaponStartAttackPrefix, WeaponStartAttackPostfix,
            WeaponReleaseAttackPrefix, WeaponReleaseAttackPostfix,
            WeaponResolveAttackPrefix, WeaponResolveAttackPostfix,
            WeaponProjectileSourcePrefix, WeaponProjectileSourcePostfix,
            MonsterApplyScalingPrefix, MonsterApplyScalingPostfix,
            BonfireOfferPrefix, BonfireOfferPostfix,
            LootRollPrefix, LootRollPostfix,
            AffinityRollPrefix, AffinityRollPostfix,
            PlayerUseItemPrefix, PlayerUseItemPostfix,
            PlayerUseKeyPrefix, PlayerUseKeyPostfix,
            UnitDeathPrefix, UnitDeathPostfix,
            RunEndPrefix, RunEndPostfix,
            RunNextLevelPrefix, RunNextLevelPostfix,
            SpawnBudgetPrefix, SpawnBudgetPostfix,
            SpawnEnemyPrefix, SpawnEnemyPostfix,
            LobbyAdmitPrefix, LobbyAdmitPostfix,
            PlayerAttackPrefix, PlayerAttackPostfix,
            PlayerJumpPrefix, PlayerJumpPostfix,
            PlayerStartRollPrefix, PlayerStartRollPostfix,
            PlayerChangeFormPrefix, PlayerChangeFormPostfix,
            PlayerRevivePrefix, PlayerRevivePostfix,
            InventoryPickUpPrefix, InventoryPickUpPostfix,
            InventoryDropPrefix, InventoryDropPostfix,
            ItemSetCursedPrefix, ItemSetCursedPostfix,
            UnitApplyStatusEffectPrefix, UnitApplyStatusEffectPostfix,
            UnitRemoveStatusEffectPrefix, UnitRemoveStatusEffectPostfix,
            MonsterDropLootPrefix, MonsterDropLootPostfix, MonsterSelectTargetPrefix, MonsterSelectTargetPostfix,
            BonfireRestPrefix, BonfireRestPostfix, BonfireCookPrefix, BonfireCookPostfix,
            ShopPricePrefix, ShopPricePostfix, ShopBuyPrefix, ShopBuyPostfix,
            SkillCooldownPrefix, SkillCooldownPostfix, CastRecoveryPrefix, CastRecoveryPostfix,
            Count
        };
        using PatchFunction = void(*)();
        ACOLYTE_API void AddPatchV2(PatchPoint point, PatchFunction callback, Priority priority);

        template<class Before, class After, PatchPoint PrefixPoint, PatchPoint PostfixPoint>
        struct Target {
            void Prefix(void(*fn)(Before&), Priority priority = Priority::Normal) const {
                AddPatchV2(PrefixPoint, reinterpret_cast<PatchFunction>(fn), priority);
            }
            void Postfix(void(*fn)(After&), Priority priority = Priority::Normal) const {
                AddPatchV2(PostfixPoint, reinterpret_cast<PatchFunction>(fn), priority);
            }
        };
    }
    namespace Player {
        inline constexpr detail::Target<CastPrefix, CastFinished, detail::PatchPoint::StartCastPrefix, detail::PatchPoint::StartCastPostfix> StartCast;
        inline constexpr detail::Target<UseSkillPrefix, UseSkillPostfix, detail::PatchPoint::UseSkillPrefix, detail::PatchPoint::UseSkillPostfix> UseSkill;
        inline constexpr detail::Target<SkillCooldown, SkillCooldownSet, detail::PatchPoint::SkillCooldownPrefix, detail::PatchPoint::SkillCooldownPostfix> SkillCooldown;
        inline constexpr detail::Target<CastRecovery, CastRecoverySet, detail::PatchPoint::CastRecoveryPrefix, detail::PatchPoint::CastRecoveryPostfix> CastRecovery;
        inline constexpr detail::Target<StatsUpdate, StatsUpdate, detail::PatchPoint::RecalculateStatsPrefix, detail::PatchPoint::RecalculateStatsPostfix> RecalculateStats;
        inline constexpr detail::Target<HurtPrefix, HurtPostfix, detail::PatchPoint::HurtPrefix, detail::PatchPoint::HurtPostfix> Hurt;
        inline constexpr detail::Target<ApplyDamagePrefix, ApplyDamagePostfix, detail::PatchPoint::ApplyDamagePrefix, detail::PatchPoint::ApplyDamagePostfix> ApplyDamage;
        inline constexpr detail::Target<HealPrefix, HealPostfix, detail::PatchPoint::HealPrefix, detail::PatchPoint::HealPostfix> Heal;
        inline constexpr detail::Target<ActionPrefix, ActionResult, detail::PatchPoint::PlayerAttackPrefix, detail::PatchPoint::PlayerAttackPostfix> Attack;
        inline constexpr detail::Target<ActionPrefix, ActionResult, detail::PatchPoint::PlayerJumpPrefix, detail::PatchPoint::PlayerJumpPostfix> Jump;
        inline constexpr detail::Target<ActionPrefix, ActionResult, detail::PatchPoint::PlayerStartRollPrefix, detail::PatchPoint::PlayerStartRollPostfix> StartRoll;
        inline constexpr detail::Target<FormChange, FormChange, detail::PatchPoint::PlayerChangeFormPrefix, detail::PatchPoint::PlayerChangeFormPostfix> ChangeForm;
        inline constexpr detail::Target<RevivePrefix, Revival, detail::PatchPoint::PlayerRevivePrefix, detail::PatchPoint::PlayerRevivePostfix> Revive;
        inline constexpr detail::Target<SpendCost, Spent, detail::PatchPoint::PlayerSpendPrefix, detail::PatchPoint::PlayerSpendPostfix> Spend;
        inline constexpr detail::Target<ItemUsePrefix, ItemUsed, detail::PatchPoint::PlayerUseItemPrefix, detail::PatchPoint::PlayerUseItemPostfix> UseItem;
        inline constexpr detail::Target<KeyUsePrefix, KeyUsed, detail::PatchPoint::PlayerUseKeyPrefix, detail::PatchPoint::PlayerUseKeyPostfix> UseKey;
    }

    namespace Unit {
        inline constexpr detail::Target<UnitHurtPrefix, UnitHurtPostfix, detail::PatchPoint::UnitHurtPrefix, detail::PatchPoint::UnitHurtPostfix> Hurt;
        inline constexpr detail::Target<UnitApplyDamagePrefix, UnitApplyDamagePostfix, detail::PatchPoint::UnitApplyDamagePrefix, detail::PatchPoint::UnitApplyDamagePostfix> ApplyDamage;
        inline constexpr detail::Target<ApplyStatusPrefix, StatusChanged, detail::PatchPoint::UnitApplyStatusEffectPrefix, detail::PatchPoint::UnitApplyStatusEffectPostfix> ApplyStatusEffect;
        inline constexpr detail::Target<RemoveStatusPrefix, StatusChanged, detail::PatchPoint::UnitRemoveStatusEffectPrefix, detail::PatchPoint::UnitRemoveStatusEffectPostfix> RemoveStatusEffect;
        inline constexpr detail::Target<Death, Death, detail::PatchPoint::UnitDeathPrefix, detail::PatchPoint::UnitDeathPostfix> Death;
    }

    namespace Inventory {
        inline constexpr detail::Target<EquipPrefix, EquipPostfix, detail::PatchPoint::EquipPrefix, detail::PatchPoint::EquipPostfix> Equip;
        inline constexpr detail::Target<PickUpPrefix, TransferResult, detail::PatchPoint::InventoryPickUpPrefix, detail::PatchPoint::InventoryPickUpPostfix> PickUp;
        inline constexpr detail::Target<TransferPrefix, TransferResult, detail::PatchPoint::InventoryDropPrefix, detail::PatchPoint::InventoryDropPostfix> Drop;
        inline constexpr detail::Target<StackCheck, StackResult, detail::PatchPoint::InventoryStackPrefix, detail::PatchPoint::InventoryStackPostfix> Stack;
    }

    namespace Item {
        inline constexpr detail::Target<CursePrefix, CurseResult, detail::PatchPoint::ItemSetCursedPrefix, detail::PatchPoint::ItemSetCursedPostfix> SetCursed;
    }

    namespace SpellEntity {
        // On the first update both Step callbacks run inside FirstStep
        inline constexpr detail::Target<SpellStep, SpellStep, detail::PatchPoint::FirstStepPrefix, detail::PatchPoint::FirstStepPostfix> FirstStep;
        inline constexpr detail::Target<SpellStep, SpellStep, detail::PatchPoint::StepPrefix, detail::PatchPoint::StepPostfix> Step;
    }

    namespace Weapon {
        inline constexpr detail::Target<Attack, Attack, detail::PatchPoint::WeaponStartAttackPrefix, detail::PatchPoint::WeaponStartAttackPostfix> StartAttack;
        inline constexpr detail::Target<Attack, Attack, detail::PatchPoint::WeaponReleaseAttackPrefix, detail::PatchPoint::WeaponReleaseAttackPostfix> ReleaseAttack;
        inline constexpr detail::Target<Attack, AttackResult, detail::PatchPoint::WeaponResolveAttackPrefix, detail::PatchPoint::WeaponResolveAttackPostfix> ResolveAttack;
        inline constexpr detail::Target<ProjectileItem, ProjectileItem, detail::PatchPoint::WeaponProjectileSourcePrefix, detail::PatchPoint::WeaponProjectileSourcePostfix> ProjectileSource;
    }

    namespace Monster {
        inline constexpr detail::Target<MonsterDropPrefix, DroppedLoot, detail::PatchPoint::MonsterDropLootPrefix, detail::PatchPoint::MonsterDropLootPostfix> DropLoot;
        inline constexpr detail::Target<TargetChoice, TargetChosen, detail::PatchPoint::MonsterSelectTargetPrefix, detail::PatchPoint::MonsterSelectTargetPostfix> SelectTarget;
        inline constexpr detail::Target<Scaling, Scaled, detail::PatchPoint::MonsterApplyScalingPrefix, detail::PatchPoint::MonsterApplyScalingPostfix> ApplyScaling;
    }

    namespace Bonfire {
        inline constexpr detail::Target<OfferingPrefix, OfferingResult, detail::PatchPoint::BonfireOfferPrefix, detail::PatchPoint::BonfireOfferPostfix> Offer;
        inline constexpr detail::Target<RestPrefix, RestResult, detail::PatchPoint::BonfireRestPrefix, detail::PatchPoint::BonfireRestPostfix> Rest;
        inline constexpr detail::Target<Cook, Cooked, detail::PatchPoint::BonfireCookPrefix, detail::PatchPoint::BonfireCookPostfix> Cook;
    }

    namespace Shop {
        inline constexpr detail::Target<ShopPrice, PricedItem, detail::PatchPoint::ShopPricePrefix, detail::PatchPoint::ShopPricePostfix> Price;
        inline constexpr detail::Target<PurchasePrefix, PurchaseResult, detail::PatchPoint::ShopBuyPrefix, detail::PatchPoint::ShopBuyPostfix> Buy;
    }

    namespace Loot {
        inline constexpr detail::Target<LootPool, LootRoll, detail::PatchPoint::LootRollPrefix, detail::PatchPoint::LootRollPostfix> Roll;
    }

    namespace Affinity {
        inline constexpr detail::Target<AffinityPool, AffinityRoll, detail::PatchPoint::AffinityRollPrefix, detail::PatchPoint::AffinityRollPostfix> Roll;
    }

    namespace Run {
        inline constexpr detail::Target<EndingPrefix, RunEnded, detail::PatchPoint::RunEndPrefix, detail::PatchPoint::RunEndPostfix> End;
        inline constexpr detail::Target<Destination, Arrived, detail::PatchPoint::RunNextLevelPrefix, detail::PatchPoint::RunNextLevelPostfix> NextLevel;
    }

    namespace Spawn {
        inline constexpr detail::Target<SpawnBudget, SpentBudget, detail::PatchPoint::SpawnBudgetPrefix, detail::PatchPoint::SpawnBudgetPostfix> Budget;
        inline constexpr detail::Target<SpawnPool, SpawnedEnemy, detail::PatchPoint::SpawnEnemyPrefix, detail::PatchPoint::SpawnEnemyPostfix> Enemy;
    }

    namespace Lobby {
        inline constexpr detail::Target<Admission, AdmissionResult, detail::PatchPoint::LobbyAdmitPrefix, detail::PatchPoint::LobbyAdmitPostfix> Admit;
    }

    namespace Projectile {
        // Some projectiles get their thrower after Level::addEntity returns
        inline constexpr detail::Target<ProjectileSpawn, ProjectileSpawn, detail::PatchPoint::SpawnPrefix, detail::PatchPoint::SpawnPostfix> Spawn;
        inline constexpr detail::Target<ImpactPrefix, ProjectileImpactResult, detail::PatchPoint::ImpactPrefix, detail::PatchPoint::ImpactPostfix> Impact;
    }
}
