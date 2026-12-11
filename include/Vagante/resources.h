#pragma once
#include <Vagante/sfml.h>
#include <map>

enum ResourceType {
    RESOURCETYPE_TEXTURE,
    RESOURCETYPE_SOUNDBUFFER,
    RESOURCETYPE_MUSIC,
    RESOURCETYPE_FONT,
    RESOURCETYPE_SHADER,
    RESOURCETYPE_TEXTURE_PROCESSED,
    RESOURCETYPE_TEXTURE_PALETTE,
    RESOURCETYPE_TEXTURE_MASK,
    RESOURCETYPE_TEXTURE_OUTLINE
};

struct ResourceBlock {
    char* data;
    uint size;
    bool managed;
};

struct ResourceArchive {
    bool loaded;
    uint checksum;
    std::map<std::string, ResourceBlock*> memoryBlocks;
    std::vector<std::pair<std::string, ResourceType>> resourceLocationDescriptor;
    char* roomData;
    char* attackData;
    char* paletteData;
};
