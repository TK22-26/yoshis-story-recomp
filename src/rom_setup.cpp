#include "rom_setup.h"
#include "rom_file.h"
#ifdef _WIN32
#include "windows/platform.h"
#else
#include <nfd.h>
#endif
#include "xxHash/xxh3.h"
#include <string>
#include <SDL.h>

namespace {
#ifdef _WIN32
// Use the owned native picker so it stays with the game and handles UTF-16 paths.
using platform::select_rom_file;
#else
// Use the same native dialog library as RT64. Handle cancellation separately
// from an initialization or dialog error (e.g. no graphical session).
bool select_rom_file(SDL_Window* owner, std::filesystem::path& selected, std::string& error) {
    if (NFD_Init() != NFD_OKAY) {
        error = "Could not initialize the ROM picker. You can also place your USA ROM in data/yoshis_story.z64.";
        return false;
    }
    const nfdnfilteritem_t filters[] = {{"Nintendo 64 ROM", "z64,n64,v64"}};
    nfdnchar_t* path = nullptr;
    const auto result = NFD_OpenDialogN(&path, filters, 1, nullptr);
    if (result == NFD_OKAY) {
        selected = path;
        NFD_FreePathN(path);
    } else if (result == NFD_ERROR) {
        const char* detail = NFD_GetError();
        error = detail ? detail : "Could not open the ROM picker.";
    }
    NFD_Quit();
    if (owner) SDL_RaiseWindow(owner);
    return result == NFD_OKAY;
}
#endif

bool valid(const std::vector<uint8_t>& data) {
    return XXH3_64bits(data.data(), data.size()) == rom_file::hash;
}
void error(SDL_Window* owner, const char* message) {
    if (SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Yoshi's Story - ROM selection", message, owner) != 0)
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "ROM selection failed: %s", message);
}
}

bool ensure_rom(const std::filesystem::path& directory, SDL_Window* owner, bool force_selection) {
    const auto stored = directory / "yoshis_story.z64";
    std::vector<uint8_t> data;
    bool converted = false;
    if (!force_selection && rom_file::read(stored, data, &converted) == rom_file::Result::Good && valid(data)) {
        // A manually placed image may also need conversion to big endian.
        if (!converted || rom_file::store(stored, data)) return true;
        error(owner, "Could not convert the ROM in the data folder. Check that the folder is writable.");
        return false;
    }
    for (;;) {
        std::filesystem::path selected;
        std::string dialog_error;
        if (!select_rom_file(owner, selected, dialog_error)) {
            if (!dialog_error.empty()) error(owner, dialog_error.c_str());
            return false;
        }
        const auto result = rom_file::read(selected, data);
        if (result != rom_file::Result::Good || !valid(data)) {
            error(owner, result == rom_file::Result::CannotRead
                ? "The selected file could not be read. Choose an accessible copy of your USA Yoshi's Story ROM."
                : "This file is not the supported USA Yoshi's Story ROM.\n\nChoose an unmodified .z64, .n64, or .v64 dump of the USA game. Your file has not been changed.");
            continue;
        }
        if (!rom_file::store(stored, data)) {
            error(owner, "The ROM could not be saved in the data folder.\n\nCheck that the data folder is writable and try again. Your selected file has not been changed.");
            return false;
        }
        return true;
    }
}
