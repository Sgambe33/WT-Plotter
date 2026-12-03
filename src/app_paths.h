#ifndef APP_PATHS_H
#define APP_PATHS_H

// Asset and data folder paths. Convert with PathToUtf8 / PathFromUtf8, not path::string(),
// which breaks non-ASCII paths on Windows.

#include <filesystem>
#include <string>

#include <SDL3/SDL.h>

inline std::string PathToUtf8(const std::filesystem::path &path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

inline std::filesystem::path PathFromUtf8(const std::string &text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Documents/wtplotter (the working directory if Documents is unknown).
inline std::filesystem::path AppDataFolder() {
    const char *documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
    return (documents ? PathFromUtf8(documents) : std::filesystem::path(".")) / "wtplotter";
}

/// Downloaded data updates (data_update.h); they take priority over the bundled assets.
inline std::filesystem::path UpdatedAssetsFolder() { return AppDataFolder() / "assets"; }

// The updated copy of an asset if there is one, else the bundled one.
inline std::filesystem::path AssetPath(const std::string &relative) {
    std::error_code ec;
    std::filesystem::path updated = UpdatedAssetsFolder() / relative;
    if (std::filesystem::exists(updated, ec)) {
        return updated;
    }
    return std::filesystem::path("assets") / relative;
}

// UTF-8 path of an image by name without extension (WebP, then PNG), or empty.
inline std::string FindImageAsset(const std::string &name) {
    std::error_code ec;
    for (const char *dir: {"map_images/", ""}) {
        for (const char *ext: {".webp", ".png"}) {
            const std::filesystem::path path = AssetPath(std::string(dir) + name + ext);
            if (std::filesystem::exists(path, ec)) {
                return PathToUtf8(path);
            }
        }
    }
    return {};
}

#endif // APP_PATHS_H
