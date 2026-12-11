#include <gameplay_patches.h>
#include <Acolyte/extradata.h>
#include <Acolyte/utils.h>
#include <Vagante/stage.h>
#include <sdk_registry.h>
#include "multiplayer/multiplayer.h"
#include <intrin.h>

using sdk::detail::PatchPoint;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static bool(__thiscall* buy)(Shop*, std::shared_ptr<Item>);
static thread_local sdk::Purchase* purchasing;
static void(__thiscall* receiveActions)(Server*, ulong64, int, Message*);
static thread_local std::map<int, int>* requestedPrices;

namespace {
    struct PriceQuote {
        std::weak_ptr<Entity> shop;
        int original = 0;
        int price = 0;
    };
    struct StockPrice {
        int shop = -1;
        int price = -1;
    };
    struct PendingPrices {
        std::vector<int> prices;
    };
    struct DisplayedPrice {
        std::weak_ptr<Entity> item;
        int price;
    };
}

static int GetPrice(Shop& shop, Item& item, int original) {
    if (purchasing && &purchasing->shop == &shop && &purchasing->item == &item) return purchasing->price;
    if (shop.clientSide && !Multiplayer::vanillaClient) {
        auto stock = sdk::ExtraData::Find<StockPrice>(&item);
        if (stock && stock->shop == shop.netId && stock->price >= 0) return stock->price;
    }
    if (!HasGameplayPatches(PatchPoint::ShopPricePrefix, PatchPoint::ShopPricePostfix)) return original;
    auto quote = sdk::ExtraData::Attach<PriceQuote>(&item);
    if (quote->shop.lock().get() == &shop && quote->original == original) return quote->price;
    // The tooltip asks every frame. Keep the same quote for the affordability check and purchase
    *quote = {shop.weak_from_this(), original, original};
    int price = original;
    sdk::ShopPrice request{shop, item, original, price};
    Dispatch(PatchPoint::ShopPricePrefix, request);
    price = (std::max)(0, price);
    if (quote->shop.lock().get() == &shop && quote->original == original) quote->price = price;
    if (shop.serverSide && !Multiplayer::vanillaHost) *sdk::ExtraData::Attach<StockPrice>(&item) = {shop.netId, price};
    sdk::PricedItem result{shop, item, original, price};
    Dispatch(PatchPoint::ShopPricePostfix, result);
    return price;
}

static void newVisit(SafetyHookContext& ctx) {
    auto shop = reinterpret_cast<Shop*>(ctx.esi);
    auto shown = sdk::ExtraData::Find<DisplayedPrice>(shop);
    if (shown) shown->item.reset();
    bool patched = HasGameplayPatches(PatchPoint::ShopPricePrefix, PatchPoint::ShopPricePostfix);
    bool publish = shop->serverSide && !Multiplayer::vanillaHost;
    if (!patched && !publish) return;
    // The buyer can only send a purchase request if the price on their screen is affordable
    auto items = shop->items;
    for (auto& item : items) {
        if (!item) continue;
        auto quote = sdk::ExtraData::Find<PriceQuote>(item.get());
        if (quote) quote->shop.reset();
        if (publish) {
            int original = int(item->cost * shop->priceModifier);
            if (patched) GetPrice(*shop, *item, original);
            else *sdk::ExtraData::Attach<StockPrice>(item.get()) = {shop->netId, original};
        }
    }
}

static int OfferedPrice(Shop& shop, Item& item, int original) {
    auto shown = sdk::ExtraData::Find<DisplayedPrice>(&shop);
    if (shown && shown->item.lock().get() == &item) return shown->price;
    return GetPrice(shop, item, original);
}

static void displayPrice(SafetyHookContext& ctx) {
    auto item = *reinterpret_cast<Item**>(ctx.ebp - 0x3AC);
    auto& shop = *reinterpret_cast<Shop*>(ctx.esi);
    ctx.eax = GetPrice(shop, *item, int(ctx.eax));
    if (HasGameplayPatches(PatchPoint::ShopPricePrefix, PatchPoint::ShopPricePostfix) ||
        (shop.clientSide && !Multiplayer::vanillaClient))
        *sdk::ExtraData::Attach<DisplayedPrice>(&shop) = {item->weak_from_this(), int(ctx.eax)};
}

static void tooltipPrice(SafetyHookContext& ctx) {
    auto item = *reinterpret_cast<Item**>(ctx.ebp - 0x20);
    ctx.ecx = GetPrice(*reinterpret_cast<Shop*>(ctx.esi), *item, int(ctx.ecx));
}

static void buyerPrice(SafetyHookContext& ctx) {
    auto& player = *reinterpret_cast<Player*>(ctx.edi);
    auto shop = player.touchingShop;
    auto index = ctx.edx;
    if (!shop || index >= shop->items.size()) {
        ctx.eip = moduleBaseAddress + 0x2D264F;
        return;
    }
    auto item = shop->items[index];
    ctx.eax = OfferedPrice(*shop, *item, int(ctx.eax));
    if (player.touchingShop != shop || index != shop->itemIndex || index >= shop->items.size() || shop->items[index] != item)
        ctx.eip = moduleBaseAddress + 0x2D264F;
    else *reinterpret_cast<std::shared_ptr<Item>**>(ctx.ebp - 0x54) = shop->items.data();
}

static void paymentPrice(SafetyHookContext& ctx) {
    auto& shop = *reinterpret_cast<Shop*>(ctx.esi);
    ctx.ecx = GetPrice(shop, *shop.targetItem, int(ctx.ecx));
}

static std::shared_ptr<Item> Selected(Shop& shop) {
    if (shop.itemIndex < 0 || size_t(shop.itemIndex) >= shop.items.size()) return {};
    return shop.items[shop.itemIndex];
}

static bool __fastcall buyDetour(Shop* shop, void*, std::shared_ptr<Item> requested) {
    bool remote = requestedPrices && uintptr_t(_ReturnAddress()) == moduleBaseAddress + 0x36E308;
    if (shop->clientSide || (!remote && !HasGameplayPatches(PatchPoint::ShopBuyPrefix, PatchPoint::ShopBuyPostfix) &&
        !HasGameplayPatches(PatchPoint::ShopPricePrefix, PatchPoint::ShopPricePostfix))) return buy(shop, requested);
    auto item = requested ? requested : Selected(*shop);
    if (!item || !shop->level || !shop->level->playerGold) return false;
    auto inStock = [&]() {
        if (!requested) return Selected(*shop) == item;
        return std::find(shop->items.begin(), shop->items.end(), item) != shop->items.end();
    };
    if (!inStock()) return false;
    int original = int(item->cost * shop->priceModifier);
    int offered = remote ? -1 : OfferedPrice(*shop, *item, original);
    if (remote) {
        auto found = requestedPrices->find(item->netId);
        if (found != requestedPrices->end()) offered = found->second;
    }
    int price = GetPrice(*shop, *item, original);
    if (remote && offered != price) *sdk::ExtraData::Attach<StockPrice>(item.get()) = {shop->netId, price};
    sdk::Purchase purchase{*shop, *item, price};
    bool bought = false;
    if (Decide<sdk::PurchasePrefix>(PatchPoint::ShopBuyPrefix, purchase) && offered == price && inStock() &&
        shop->level && shop->level->playerGold && *shop->level->playerGold >= price) {
        PatchScope scope(purchasing, purchase);
        bought = buy(shop, requested);
    }
    sdk::PurchaseResult result{purchase, bought};
    Dispatch(PatchPoint::ShopBuyPostfix, result);
    return bought;
}

static void queuePrice(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaClient) return;
    auto& shop = *reinterpret_cast<Shop*>(ctx.esi);
    auto player = shop.activePlayers.front();
    auto item = Selected(shop);
    auto pending = sdk::ExtraData::Attach<PendingPrices>(player.get());
    pending->prices.resize(player->netShopTryBuy.size(), -1);
    if (item && !pending->prices.empty())
        pending->prices.back() = OfferedPrice(shop, *item, int(item->cost * shop.priceModifier));
}

static void sendPrice(SafetyHookContext& ctx) {
    if (Multiplayer::vanillaClient) return;
    auto player = reinterpret_cast<Player*>(ctx.edi);
    auto pending = sdk::ExtraData::Find<PendingPrices>(player);
    auto index = ctx.esi;
    int price = pending && index < pending->prices.size() ? pending->prices[index] : -1;
    Multiplayer::WriteBits(reinterpret_cast<Message*>(ctx.ebp - 0x5C), price, 32, false);
}

static void __fastcall receiveActionsDetour(Server* server, void*, ulong64 peer, int slot, Message* message) {
    if (Multiplayer::vanillaHost) return receiveActions(server, peer, slot, message);
    std::map<int, int> prices;
    PatchScope scope(requestedPrices, prices);
    receiveActions(server, peer, slot, message);
}

static void readPrice(SafetyHookContext& ctx) {
    if (!requestedPrices) return;
    auto message = reinterpret_cast<Message*>(ctx.esi);
    int price = Multiplayer::ReadBits(message, 32, false);
    if (!message->overflowed) requestedPrices->emplace(int(ctx.eax), price);
}

static void InitShopPatches() {
    sdk::ExtraData::Register<StockPrice>("Acolyte.ShopPrice", {
        .replicate = true,
        .write = [](StockPrice& stock) { return std::string(reinterpret_cast<char*>(&stock), sizeof(stock)); },
        .read = [](StockPrice& stock, std::string_view bytes) {
            if (bytes.size() == sizeof(stock)) memcpy(&stock, bytes.data(), sizeof(stock));
        }
    });
    static SafetyHookMid visit = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x375C55), newVisit);
    static SafetyHookMid display = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x373D78), displayPrice);
    static SafetyHookMid tooltip = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x373895), tooltipPrice);
    static SafetyHookMid affordability = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2D2429), buyerPrice);
    static SafetyHookMid payment = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3757C6), paymentPrice);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3754D0), buyDetour, reinterpret_cast<void**>(&buy));
    static SafetyHookMid queued = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x3755BD), queuePrice);
    static SafetyHookMid send = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15D225), sendPrice);
    Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36DB50), receiveActionsDetour, reinterpret_cast<void**>(&receiveActions));
    static SafetyHookMid receive = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x36E03B), readPrice);
}
SDK_REGISTER(InitShopPatches);
