#pragma once
// PlayStation button prompts (CLAUDE.md §5.2 "automatic glyph switching"; docs/phase4-modern.md
// "Button prompts").
//
// The title draws its controller prompts from images in its menu package (assets.xzp, read by
// XUI through skin_default.xur): A.png, B.png, X.png, Y.png (40 x 40 glossy balls with a black
// letter), B_Bright_Halo.png and X_Bright_Halo.png (64 x 64, a ball in a coloured glow) and
// RT_in.png / RT_out.png (64 x 64, a trigger with "RT"). XUI uploads each as an R8G8B8A8
// texture whose texels are the PNG's pixels with red and blue exchanged (checked against
// --dump-textures: A.png and B.png byte for byte).
//
// Load reads those PNGs from the player's own package, so nothing of the game's is in this
// repository, and remembers the hash of the texels each would upload as. When the renderer
// uploads a texture with one of those hashes and the PlayStation set is active, it uploads the
// PlayStation version instead (CommandProcessor::BindTexture), drawn here from the game's own
// image so that it keeps its look:
//   - the ball keeps its shading (its gloss and rim) in graphite instead of the colour, the
//     letter is painted out with the ball's shading of that row, and the symbol is drawn in the
//     letter's place with the letter's black outline: A -> cross, B -> circle, X -> square,
//     Y -> triangle (DualShock / DualSense face buttons), each in its usual colour;
//   - the glow of the focused B and X takes the symbol's colour;
//   - the trigger keeps its own "R" and the "T" becomes a "2" in the same white-on-black
//     lettering (R2).
// The symbols are plain geometric shapes, drawn here.

#include "material_overrides.h"
#include "rhi.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class ButtonGlyphs
{
public:
    enum class Set
    {
        Xbox,       // the title's own images
        PlayStation // drawn by Generate
    };
    enum class Kind
    {
        FaceA, FaceB, FaceX, FaceY, // 40 x 40 balls
        HaloB, HaloX,               // 64 x 64 focused balls in a glow
        Trigger                     // RT_in / RT_out
    };
    struct Image
    {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> texels; // 4 bytes a texel in the upload's layout (B, G, R, A)
    };

    // The images of the menu package at `package` (the mods folder's assets.xzp). False, logged,
    // if it cannot be read: the title's prompts are then always used.
    bool Load(const std::filesystem::path& package);
    bool Loaded() const { return !m_by_hash.empty(); }

    // The glyph a texture of this size whose texels hash (XXH3, 64-bit, no seed) to `hash` is,
    // or false.
    bool Match(uint32_t width, uint32_t height, uint64_t hash, Kind& kind) const;
    // The PlayStation image for an uploaded glyph, as a replacement texture of `format` (the
    // guest's; made on first use, then kept). The texels are those the title uploaded.
    const MaterialOverrides::Image& PlayStation(Kind kind, Rhi::Format format, uint32_t width, uint32_t height,
                                                const uint8_t* texels);

    static const char* Name(Kind kind);
    static const char* Name(Set set) { return set == Set::PlayStation ? "PlayStation" : "Xbox"; }

    // Exposed for the unit test (button_glyphs_test.cpp).
    // The pixels (R, G, B, A) of an 8-bit RGBA PNG without interlacing; false (error set) for
    // any other kind.
    static bool DecodePng(const std::vector<uint8_t>& file, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba,
                          std::string& error);
    // The files of an XUIZ package (tools/xui_mod.py xzp_read): name -> data.
    static bool ReadPackage(const std::vector<uint8_t>& file, std::unordered_map<std::string, std::vector<uint8_t>>& out,
                            std::string& error);
    // The PlayStation version of a glyph image (upload layout in, upload layout out).
    static Image Generate(Kind kind, uint32_t width, uint32_t height, const uint8_t* texels);

private:
    struct Key
    {
        uint64_t hash;
        uint32_t size; // width << 16 | height
        bool operator==(const Key& o) const { return hash == o.hash && size == o.size; }
    };
    struct KeyHash
    {
        size_t operator()(const Key& k) const { return size_t(k.hash ^ k.size); }
    };
    std::unordered_map<Key, Kind, KeyHash> m_by_hash;
    std::unordered_map<Key, MaterialOverrides::Image, KeyHash> m_made;
};
