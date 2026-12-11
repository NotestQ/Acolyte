#pragma once
#include <Acolyte/extradata.h>
#include <Vagante/items.h>
#include <tuple>

namespace sdk::Net {
    struct Peer {
        uint64_t id = 0;
        std::string name;
        std::shared_ptr<::Player> player;
        unsigned slot = 0;
        uint64_t steamId = 0;
    };

    struct RpcInfo { Peer sender; };
    ACOLYTE_API bool IsHost();
    ACOLYTE_API std::vector<Peer> Players();

    namespace detail {
        struct Argument {
            std::shared_ptr<Entity> object;
            std::string bytes;
        };
        using Arguments = std::vector<Argument>;
        using Dispatch = bool(*)(const Arguments&, const RpcInfo&);
        enum class Route { Server, Client, AllClients };
        ACOLYTE_API bool RegisterRpc(void* function, std::string name, Dispatch dispatch);
        ACOLYTE_API bool Send(Route route, uint64_t target, void* function, Arguments arguments);

        template<class P>
        using Object = std::remove_cv_t<std::remove_pointer_t<std::remove_cvref_t<P>>>;

        template<class P>
        constexpr bool gameObject = std::is_base_of_v<Entity, Object<P>>;

        template<class T>
        bool Matches(Entity& entity) {
            if constexpr (std::is_same_v<T, Entity>) return true;
            else if constexpr (std::is_same_v<T, ::Item>) return entity.type == TYPE_ITEM;
            else if constexpr (std::is_same_v<T, ::Player>) return entity.type == TYPE_PLAYER;
            else if constexpr (std::is_same_v<T, ::Monster>) return entity.isMonster;
            else if constexpr (std::is_same_v<T, ::Unit>) return entity.isUnit;
            else static_assert(sizeof(T) == 0, "Unsupported RPC game object type");
        }

        template<class P>
        Argument MakeArgument(P&& value) {
            if constexpr (gameObject<P>) {
                Entity* object;
                if constexpr (std::is_pointer_v<std::remove_reference_t<P>>) object = const_cast<Object<P>*>(value);
                else object = const_cast<Object<P>*>(&value);
                if (!object) throw std::invalid_argument("Missing RPC object");
                auto lifetime = object->weak_from_this().lock();
                if (!lifetime) throw std::invalid_argument("Destroyed RPC object");
                return {std::move(lifetime), {}};
            } else {
                Argument arg;
                ExtraData::detail::Encode(arg.bytes, value);
                return arg;
            }
        }

        template<class P>
        using Stored = std::conditional_t<gameObject<P>, Object<P>*, std::remove_cvref_t<P>>;

        template<class P>
        bool ReadArgument(const Arguments& arguments, size_t& index, const RpcInfo& info, Stored<P>& value) {
            if constexpr (std::is_same_v<std::remove_cvref_t<P>, RpcInfo>) value = info;
            else {
                if (index == arguments.size()) return false;
                const auto& arg = arguments[index++];
                if constexpr (gameObject<P>) {
                    if (!arg.object || !Matches<Object<P>>(*arg.object)) return false;
                    value = static_cast<Object<P>*>(arg.object.get());
                } else return !arg.object && ExtraData::detail::ReadValue(arg.bytes, value);
            }
            return true;
        }

        template<class P>
        decltype(auto) Get(Stored<P>& value) {
            if constexpr (gameObject<P> && !std::is_pointer_v<std::remove_reference_t<P>>) return *value;
            else return (value);
        }

        template<auto Function, class... P, size_t... I>
        bool Invoke(const Arguments& args, const RpcInfo& info, void(*)(P...), std::index_sequence<I...>) {
            std::tuple<Stored<P>...> values;
            size_t next = 0;
            if (!(ReadArgument<P>(args, next, info, std::get<I>(values)) && ...) || next != args.size()) return false;
            Function(Get<P>(std::get<I>(values))...);
            return true;
        }

        template<auto Function, class... P>
        bool Register(std::string name, void(*)(P...)) {
            return RegisterRpc(reinterpret_cast<void*>(Function), std::move(name),
                +[](const Arguments& args, const RpcInfo& info) {
                    return Invoke<Function>(args, info, Function, std::index_sequence_for<P...>{});
                });
        }

        template<class Param, class Arg>
        Argument Convert(Arg&& value) {
            return MakeArgument(static_cast<Param>(std::forward<Arg>(value)));
        }

        template<class... P>
        auto RemoteParameters(void(*)(P...)) {
            return std::tuple_cat([] {
                if constexpr (std::is_same_v<std::remove_cvref_t<P>, RpcInfo>) return std::tuple<>{};
                else return std::tuple<std::type_identity<P>>{};
            }()...);
        }

        template<class F, class... A, size_t... I>
        bool Call(Route route, uint64_t peer, F function, std::index_sequence<I...>, A&&... args) {
            using Params = decltype(RemoteParameters(function));
            static_assert(sizeof...(A) == std::tuple_size_v<Params>, "Wrong number of RPC arguments");
            try {
                return Send(route, peer, reinterpret_cast<void*>(function),
                    {Convert<typename std::tuple_element_t<I, Params>::type>(std::forward<A>(args))...});
            } catch (const std::exception&) { return false; }
        }
    }

    template<class F, class... A>
    bool ToServer(F function, A&&... args) {
        return detail::Call(detail::Route::Server, 0, function, std::index_sequence_for<A...>{}, std::forward<A>(args)...);
    }
    template<class F, class... A>
    bool ToClient(const Peer& peer, F function, A&&... args) {
        return detail::Call(detail::Route::Client, peer.id, function, std::index_sequence_for<A...>{}, std::forward<A>(args)...);
    }
    template<class F, class... A>
    bool ToAllClients(F function, A&&... args) {
        return detail::Call(detail::Route::AllClients, 0, function, std::index_sequence_for<A...>{}, std::forward<A>(args)...);
    }
}
