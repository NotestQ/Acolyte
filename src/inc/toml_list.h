#pragma once
#include "toml.hpp"
#include <algorithm>
#include <string>
#include <vector>

inline std::vector<std::string> ReadStringList(toml::node_view<toml::node> node) {
    std::vector<std::string> result;
    if (auto list = node.as_array()) {
        for (auto& entry : *list) {
            auto text = entry.value<std::string>();
            if (text && !std::ranges::contains(result, *text)) result.push_back(std::move(*text));
        }
    }
    return result;
}
