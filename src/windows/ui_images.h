#pragma once
struct ImFontAtlas;

namespace ui_images {
// The in-game renderer shares its font atlas with these small UI images, so
// they work with both RT64 graphics backends without SDL texture handles.
struct AtlasImage {
    int rect = -1, width = 0, height = 0;
};
struct AtlasImages {
    AtlasImage egg, github, xbox, playstation;
    void load(ImFontAtlas* atlas, float density);
};
} // namespace ui_images
