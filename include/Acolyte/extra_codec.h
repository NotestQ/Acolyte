#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace sdk::ExtraData::detail {
    // Each field has its own length. Older mods can skip a field they don't know yet
    constexpr size_t maxRecordBytes = 1024 * 1024;
    constexpr size_t maxElements = 16384;

    inline void Append(std::string& out, std::string_view bytes) {
        if (bytes.size() > maxRecordBytes - out.size()) throw std::length_error("Extra data record too large");
        out.append(bytes);
    }

    template<typename T>
    void Number(std::string& out, const T& number) {
        static_assert(std::endian::native == std::endian::little);
        Append(out, {reinterpret_cast<const char*>(&number), sizeof(T)});
    }

    template<typename T>
    bool Number(std::string_view& in, T& number) {
        if (in.size() < sizeof(T)) return false;
        std::memcpy(&number, in.data(), sizeof(T));
        in.remove_prefix(sizeof(T));
        return true;
    }

    inline void Blob(std::string& out, std::string_view bytes) {
        if (bytes.size() > maxRecordBytes) throw std::length_error("Extra data field too large");
        Number(out, uint32_t(bytes.size()));
        Append(out, bytes);
    }

    inline bool Blob(std::string_view& in, std::string_view& bytes) {
        uint32_t size;
        if (!Number(in, size) || size > in.size()) return false;
        bytes = in.substr(0, size);
        in.remove_prefix(size);
        return true;
    }

    template<class> struct Sequence {};
    template<class T, class A> struct Sequence<std::vector<T, A>> { using Element = T; };
    template<class> struct Fixed {};
    template<class T, size_t N> struct Fixed<std::array<T, N>> { using Element = T; };
    template<class> struct Maybe {};
    template<class T> struct Maybe<std::optional<T>> { using Element = T; };
    template<class> struct Dictionary {};
    template<class K, class V, class C, class A> struct Dictionary<std::map<K, V, C, A>> { using Key = K; using Value = V; };

    template<class T>
    void Encode(std::string& out, const T& value, size_t& remaining);
    template<class T>
    void Encode(std::string& out, const T& value) {
        size_t remaining = maxElements;
        Encode(out, value, remaining);
    }
    template<class T>
    bool Decode(std::string_view& in, T& value, size_t& remaining);

    struct WriteFields {
        std::string& out;
        size_t& remaining;
        template<class T>
        void operator()(std::string_view name, const T& value) {
            if (!remaining) throw std::length_error("Too many extra data fields");
            --remaining;
            Blob(out, name);
            std::string bytes;
            Encode(bytes, value, remaining);
            Blob(out, bytes);
        }
    };

    struct ReadFields {
        std::map<std::string_view, std::string_view> fields;
        size_t& remaining;
        bool valid = true;
        template<class T>
        void operator()(std::string_view name, T& value) {
            auto field = fields.find(name);
            if (field == fields.end() || !valid) return;
            auto bytes = field->second;
            valid = Decode(bytes, value, remaining) && bytes.empty();
        }
    };

    template<class T>
    void Encode(std::string& out, const T& value, size_t& remaining) {
        if constexpr (std::is_same_v<T, bool>) Number(out, uint8_t(value));
        else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) Number(out, value);
        else if constexpr (std::is_same_v<T, std::string>) Blob(out, value);
        else if constexpr (requires { typename Maybe<T>::Element; }) {
            Number(out, uint8_t(value.has_value()));
            if (value) Encode(out, *value, remaining);
        } else if constexpr (requires { typename Fixed<T>::Element; }) {
            for (const auto& element : value) Encode(out, element, remaining);
        } else if constexpr (requires { typename Sequence<T>::Element; }) {
            if (value.size() > remaining) throw std::length_error("Too many extra data elements");
            remaining -= value.size();
            Number(out, uint32_t(value.size()));
            for (const typename Sequence<T>::Element& element : value) Encode(out, element, remaining);
        } else if constexpr (requires { typename Dictionary<T>::Key; }) {
            if (value.size() > remaining) throw std::length_error("Too many extra data entries");
            remaining -= value.size();
            Number(out, uint32_t(value.size()));
            for (const auto& [key, element] : value) {
                Encode(out, key, remaining);
                Encode(out, element, remaining);
            }
        } else if constexpr (requires { AcolyteFields(value, WriteFields{out, remaining}); }) {
            std::string fields;
            AcolyteFields(value, WriteFields{fields, remaining});
            Blob(out, fields);
        } else static_assert(sizeof(T) == 0, "Unsupported extra data field. Provide a custom codec for this type");
    }

    template<class T>
    bool Decode(std::string_view& in, T& value, size_t& remaining) {
        if constexpr (std::is_same_v<T, bool>) {
            uint8_t number;
            if (!Number(in, number) || number > 1) return false;
            value = number != 0;
        } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) return Number(in, value);
        else if constexpr (std::is_same_v<T, std::string>) {
            std::string_view bytes;
            if (!Blob(in, bytes)) return false;
            value.assign(bytes);
        } else if constexpr (requires { typename Maybe<T>::Element; }) {
            bool present;
            if (!Decode(in, present, remaining)) return false;
            value.reset();
            if (present) return Decode(in, value.emplace(), remaining);
        } else if constexpr (requires { typename Fixed<T>::Element; }) {
            for (auto& element : value)
                if (!Decode(in, element, remaining)) return false;
        } else if constexpr (requires { typename Sequence<T>::Element; } || requires { typename Dictionary<T>::Key; }) {
            uint32_t count;
            if (!Number(in, count) || count > remaining) return false;
            remaining -= count;
            value.clear();
            for (uint32_t i = 0; i < count; ++i) {
                if constexpr (requires { typename Sequence<T>::Element; }) {
                    typename Sequence<T>::Element element{};
                    if (!Decode(in, element, remaining)) return false;
                    value.push_back(std::move(element));
                } else {
                    typename Dictionary<T>::Key key{};
                    typename Dictionary<T>::Value element{};
                    if (!Decode(in, key, remaining) || !Decode(in, element, remaining) ||
                        !value.emplace(std::move(key), std::move(element)).second) return false;
                }
            }
        } else {
            std::string_view fields;
            if (!Blob(in, fields)) return false;
            ReadFields reader{{}, remaining};
            while (!fields.empty()) {
                std::string_view name, bytes;
                if (!remaining || !Blob(fields, name) || name.empty() || !Blob(fields, bytes) ||
                    !reader.fields.emplace(name, bytes).second) return false;
                --remaining;
            }
            AcolyteFields(value, reader);
            return reader.valid;
        }
        return true;
    }

    template<class T>
    bool ReadValue(std::string_view bytes, T& value) {
        if (bytes.size() > maxRecordBytes) return false;
        T next{};
        size_t remaining = maxElements;
        if (!Decode(bytes, next, remaining) || !bytes.empty()) return false;
        value = std::move(next);
        return true;
    }
}
