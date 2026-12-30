#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// A kind of asset, such as textures.
struct AssetKind {
    const char *english, *chinese;
    std::vector<const char*> classes;  // of the engine; those that a game does not have are left out
    bool pictures = false;             // has something to show
};

// A texture, model, sound or the like that belongs to the game.
struct GameAsset {
    ObjectPtr object;  // null: only in the files of the game, not loaded. Just in Unreal games
    std::string name;
    std::string type;  // its class, without the namespace; empty if it is not loaded
    std::string path;  // only in Unreal games: what the engine loads it by
    std::string cls;   // only in Unity games: its class as scripts write it
};

// Lua that gives the asset, to paste into a script.
inline std::string lua_code(const GameAsset& a) {
    const auto quoted = [](const std::string& text) {
        std::string out = "'";
        for (const char c : text) {
            if (c == '\'' || c == '\\') out += '\\';
            if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else out += c;
        }
        return out + "'";
    };
    if (!a.path.empty()) return "Lens.class('Engine.KismetSystemLibrary').LoadAsset_Blocking(" + quoted(a.path) + ")";
    return "require('unity-assets').find(" + quoted(a.cls) + ", " + quoted(a.name) + ")";
}

struct AssetPart {
    bool done = true;  // otherwise ask again: the work is spread over several frames
    std::vector<GameAsset> assets;
    std::string error;
};

struct AssetPicture {
    unsigned width = 0, height = 0;    // what is in `pixels`
    float shape = 1;                   // width by height of the original, which may be different
    std::vector<std::uint8_t> pixels;  // RGBA, from the top; empty if there is no picture
    std::string from;                  // the texture, if it is only one of those that a material uses
    std::string error;
};

// Some shaders keep other things than transparency in the alpha channel. A picture without anything to see helps nobody.
inline bool all_clear(const AssetPicture& p) {
    for (std::size_t i = 3; i < p.pixels.size(); i += 4)
        if (p.pixels[i] >= 8) return false;
    return true;
}

struct AssetDetails {
    bool alive = false;
    std::vector<std::pair<std::string, std::string>> facts;
    std::string text;  // what a text asset contains, or its beginning
};

// The assets of the running game, whichever the engine. Only uses IRuntime. Everything except kinds() must run on the main thread.
class GameAssets {
public:
    explicit GameAssets(IRuntime& rt);
    virtual ~GameAssets();

    virtual const std::vector<AssetKind>& kinds() const;
    // The next part of the assets of a kind. `restart` begins anew.
    virtual AssetPart list(std::size_t kind, bool restart);
    // `most`: pixels along the longer side. `square`: fills a square of that size instead of keeping the shape.
    virtual AssetPicture picture(const ObjectPtr& object, unsigned most, bool square);
    // Unreal keeps textures that are not on the screen in low detail. Has it load all of one that picture() shows, which takes
    // a few frames, or lets it go again. True if that has changed anything.
    virtual bool full_detail(const ObjectPtr& object, bool on);
    virtual AssetDetails details(const ObjectPtr& object);
    // Has an Unreal game load an asset from its files, which it waits for.
    virtual GameAsset load(const std::string& path, std::string& error);

private:
    struct Impl;
    struct Unity;
    struct Unreal;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lens
