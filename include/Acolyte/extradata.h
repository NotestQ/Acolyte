#pragma once
#include <Acolyte/exports.h>
#include <Acolyte/extra_codec.h>
#include <Vagante/entities.h>
#include <sigslot/signal.hpp>
#include <memory>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <utility>
#include <functional>
#include <concepts>
#include <string_view>

namespace sdk::ExtraData {
    template<class T, class Owner> struct Attachment;
}
namespace sdk::Net {
    template<class T, class Owner> bool SyncToServer(const ExtraData::Attachment<T, Owner>& handle);
}

namespace sdk::ExtraData {
    // Release any stored handles and stop using extra data here, Attach can't create more during shutdown
    ACOLYTE_API extern sigslot::signal<> OnShutdown;

    struct LocalStorage {};
    inline constexpr LocalStorage Local;

    namespace detail {
        struct Codec {
            std::string type;
            std::string name;
            bool save;
            bool replicate;
            std::shared_ptr<void>(*create)();
            std::function<void(void*, void*)> copy;
            std::function<std::string(void*)> write;
            std::function<void(void*, std::string_view)> read;
        };
        ACOLYTE_API bool RegisterCodec(Codec codec);
        ACOLYTE_API bool RegisterSharedCodec(Codec codec, void(*assign)(void*, void*));
        ACOLYTE_API std::shared_ptr<void> KeyedData(std::shared_ptr<void> owner, bool inventory,
            std::shared_ptr<::Player> player, bool local, std::string type, std::shared_ptr<void>(*create)());
        using ReadyCallback = std::move_only_function<void(std::shared_ptr<void>)>;
        ACOLYTE_API void WhenData(std::shared_ptr<void> owner, bool inventory, std::shared_ptr<::Player> player,
            bool local, std::string type, std::shared_ptr<void>(*create)(), ReadyCallback callback);
        ACOLYTE_API bool Publish(std::shared_ptr<void> data, std::string type);
        ACOLYTE_API std::shared_ptr<void> GetLifetime(Entity* owner);
        ACOLYTE_API std::shared_ptr<void> GetLifetime(::Inventory* owner);
        ACOLYTE_API std::shared_ptr<void> FindData(std::shared_ptr<void> lifetime, std::string type);
        ACOLYTE_API std::shared_ptr<void> AttachData(std::shared_ptr<void> lifetime, std::string type,
            std::shared_ptr<void>(*create)());
        ACOLYTE_API bool CopyData(std::shared_ptr<void> from, std::shared_ptr<void> to, std::string type);
        ACOLYTE_API std::shared_ptr<void> FindOwner(void* extra, std::string type);
    }

    template<class T>
    struct Storage {
        bool save = false;
        bool replicate = false;
        void (*copy)(T& from, T& to) = nullptr;
        std::string (*write)(T&) = nullptr;
        void (*read)(T&, std::string_view) = nullptr;
    };

    // Saves and multiplayer use this name to find the same storage again. write can return binary data
    template<class T>
    bool Register(std::string name, Storage<T> storage) {
        if ((storage.save || storage.replicate) && (!storage.read || !storage.write)) return false;
        detail::Codec codec{typeid(T).raw_name(), std::move(name), storage.save, storage.replicate,
            []() -> std::shared_ptr<void> { return std::make_shared<T>(); }};
        if (storage.copy) {
            codec.copy = [copy = storage.copy](void* from, void* to) {
                copy(*static_cast<T*>(from), *static_cast<T*>(to));
            };
        }
        if (storage.write) {
            codec.write = [write = storage.write](void* data) {
                return write(*static_cast<T*>(data));
            };
        }
        if (storage.read) {
            codec.read = [read = storage.read](void* data, std::string_view bytes) {
                read(*static_cast<T*>(data), bytes);
            };
        }
        return detail::RegisterCodec(std::move(codec));
    }

    template<class T>
    bool RegisterShared(std::string name, bool save, Storage<T> storage) {
        if (!storage.write || !storage.read) return false;
        detail::Codec codec{typeid(T).raw_name(), std::move(name), save, false,
            []() -> std::shared_ptr<void> { return std::make_shared<T>(); }};
        codec.write = [write = storage.write](void* data) { return write(*static_cast<T*>(data)); };
        codec.read = [read = storage.read](void* data, std::string_view bytes) { read(*static_cast<T*>(data), bytes); };
        if (storage.copy) codec.copy = [copy = storage.copy](void* from, void* to) {
            copy(*static_cast<T*>(from), *static_cast<T*>(to));
        };
        void(*assign)(void*, void*) = nullptr;
        if constexpr (std::is_move_assignable_v<T>) assign = +[](void* from, void* to) {
            *static_cast<T*>(to) = std::move(*static_cast<T*>(from));
        };
        if (!assign && !codec.copy) return false;
        return detail::RegisterSharedCodec(std::move(codec), assign);
    }

    namespace detail {
        template<class T>
        bool RegisterFields(std::string name, bool save) {
            return RegisterShared<T>(std::move(name), save, {
                .write = +[](T& value) {
                    std::string out;
                    Encode(out, value);
                    return out;
                },
                .read = +[](T& value, std::string_view bytes) {
                    if (!ReadValue(bytes, value)) throw std::invalid_argument("Invalid extra data fields");
                }
            });
        }
    }

    // Keep the handle while using the extra data, the player or item can still be destroyed
    template<typename T, typename Owner>
    struct Attachment {
    private:
        // Keep owner first, the old extra's destructor can call GetOwner during assignment
        Owner* owner = nullptr;
        std::shared_ptr<T> data;

        Attachment(std::shared_ptr<T> data, Owner* owner) : owner(owner), data(std::move(data)) {}

        template<bool Create, typename Extra, typename Object, typename Callback>
        friend Attachment<Extra, Object> GetAttachment(Object*, ::Player*, bool, Callback);
        friend bool sdk::Net::SyncToServer<T, Owner>(const Attachment&);

    public:
        Attachment() = default;

        explicit operator bool() const { return bool(data); }
        T* get() const { return data.get(); }
        T* operator->() const { return data.get(); }
        T& operator*() const { return *data; }

        // Returns empty if the owner has been destroyed
        std::shared_ptr<Owner> GetOwner() const {
            auto lifetime = detail::FindOwner(data.get(), typeid(T).raw_name());
            if (!lifetime) return {};
            return std::shared_ptr<Owner>(lifetime, owner);
        }
    };

    template<bool Create, typename T, typename Owner, typename Callback = std::nullptr_t>
    Attachment<T, Owner> GetAttachment(Owner* owner, ::Player* player, bool local, Callback callback = nullptr) {
        auto secondary = std::static_pointer_cast<::Player>(detail::GetLifetime(player));
        if (player && !secondary) {
            if constexpr (Create) throw std::runtime_error("Extra data player has been destroyed");
            return {};
        }
        std::shared_ptr<void>(*factory)() = nullptr;
        if constexpr (Create) factory = +[]() -> std::shared_ptr<void> { return std::make_shared<T>(); };
        if constexpr (std::is_same_v<Callback, std::nullptr_t>) {
            auto data = detail::KeyedData(detail::GetLifetime(owner), std::is_same_v<Owner, ::Inventory>,
                std::move(secondary), local, typeid(T).raw_name(), factory);
            return {std::static_pointer_cast<T>(std::move(data)), owner};
        } else {
            detail::WhenData(detail::GetLifetime(owner), std::is_same_v<Owner, ::Inventory>,
                std::move(secondary), local, typeid(T).raw_name(), factory,
                [owner, callback = std::move(callback)](std::shared_ptr<void> data) mutable {
                    callback(Attachment<T, Owner>{std::static_pointer_cast<T>(std::move(data)), owner});
                });
            return {};
        }
    }

    // A client gets an empty handle until the host supplies the initial shared value. Call Attach or Find again
    // Calling Attach again returns the same data. Mods sharing T should include the same definition
    // Call from a game callback while the owner is alive, access to T's fields isn't locked
    template<typename T, typename Owner>
    Attachment<T, Owner> Attach(Owner* owner, ::Player* player = nullptr) {
        return GetAttachment<true, T>(owner, player, false);
    }

    template<typename T, typename Owner>
    Attachment<T, Owner> Attach(Owner* owner, LocalStorage) {
        return GetAttachment<true, T>(owner, nullptr, true);
    }

    template<typename T, typename Owner>
    Attachment<T, Owner> Attach(Owner* owner, ::Player* player, LocalStorage) {
        return GetAttachment<true, T>(owner, player, true);
    }

    // Run once when the attachment is usable. The owner and any player key must still be alive
    template<typename T, typename Owner, std::invocable<Attachment<T, Owner>> Callback>
    void Attach(Owner* owner, Callback callback) {
        GetAttachment<true, T>(owner, nullptr, false, std::move(callback));
    }

    template<typename T, typename Owner, std::invocable<Attachment<T, Owner>> Callback>
    void Attach(Owner* owner, ::Player* player, Callback callback) {
        GetAttachment<true, T>(owner, player, false, std::move(callback));
    }

    template<typename T, typename Owner, std::invocable<Attachment<T, Owner>> Callback>
    void Attach(Owner* owner, LocalStorage, Callback callback) {
        GetAttachment<true, T>(owner, nullptr, true, std::move(callback));
    }

    template<typename T, typename Owner, std::invocable<Attachment<T, Owner>> Callback>
    void Attach(Owner* owner, ::Player* player, LocalStorage, Callback callback) {
        GetAttachment<true, T>(owner, player, true, std::move(callback));
    }

    // Copies just T using the copy function you registered for it
    template<typename T, typename From, typename To>
    bool Copy(From* from, To* to) {
        return detail::CopyData(detail::GetLifetime(from), detail::GetLifetime(to), typeid(T).raw_name());
    }

    // Doesn't create anything, check the handle before using it
    template<typename T, typename Owner>
    Attachment<T, Owner> Find(Owner* owner, ::Player* player = nullptr) {
        return GetAttachment<false, T>(owner, player, false);
    }

    template<typename T, typename Owner>
    Attachment<T, Owner> Find(Owner* owner, LocalStorage) {
        return GetAttachment<false, T>(owner, nullptr, true);
    }

    template<typename T, typename Owner>
    Attachment<T, Owner> Find(Owner* owner, ::Player* player, LocalStorage) {
        return GetAttachment<false, T>(owner, player, true);
    }
}

namespace sdk::Net {
    template<class T, class Owner>
    bool SyncToServer(const ExtraData::Attachment<T, Owner>& handle) {
        return ExtraData::detail::Publish(handle.data, typeid(T).raw_name());
    }
}
