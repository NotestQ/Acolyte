#pragma once
#include <extra_storage.h>
#include <Vagante/save.h>

namespace SaveSelections {
    enum Kind { Class, Background, Affinity };
    void Register(Kind kind, int id, std::string name);
    bool IsVanilla(GameSave& save);
    bool Write(GameSave& save, std::vector<std::shared_ptr<GameSave>>& groups, sdk::ExtraData::detail::Records& records);
    bool Read(GameSave& save, std::vector<std::shared_ptr<GameSave>>& groups, sdk::ExtraData::detail::Records& records, std::string& error);
}
