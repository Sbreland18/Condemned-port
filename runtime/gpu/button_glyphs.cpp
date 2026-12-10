#include "button_glyphs.h"

#include "log.h"

#define XXH_INLINE_ALL
#include <xxhash.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

namespace
{
    uint32_t Be32(const uint8_t* p)
    {
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }

    // The package's images and what each is.
    struct Source
    {
        const char* file;
        ButtonGlyphs::Kind kind;
    };
    constexpr Source kSources[] = {
        {"A.png", ButtonGlyphs::Kind::FaceA},           {"B.png", ButtonGlyphs::Kind::FaceB},
        {"X.png", ButtonGlyphs::Kind::FaceX},           {"Y.png", ButtonGlyphs::Kind::FaceY},
        {"B_Bright_Halo.png", ButtonGlyphs::Kind::HaloB}, {"X_Bright_Halo.png", ButtonGlyphs::Kind::HaloX},
        {"RT_in.png", ButtonGlyphs::Kind::Trigger},     {"RT_out.png", ButtonGlyphs::Kind::Trigger},
    };

    // Linear-ish working colour (the texels' own encoding; only shapes and tones are changed).
    struct Px
    {
        float r = 0, g = 0, b = 0, a = 0;
    };
    float Luma(const Px& p)
    {
        return 0.299f * p.r + 0.587f * p.g + 0.114f * p.b;
    }
    float Saturation(const Px& p)
    {
        const float mx = std::max({p.r, p.g, p.b}), mn = std::min({p.r, p.g, p.b});
        return mx > 0.0f ? (mx - mn) / mx : 0.0f;
    }

    struct Canvas
    {
        uint32_t w, h;
        std::vector<Px> px;
        Px& at(int x, int y) { return px[size_t(y) * w + size_t(x)]; }
        const Px& at(int x, int y) const { return px[size_t(y) * w + size_t(x)]; }
    };
    Canvas FromTexels(uint32_t w, uint32_t h, const uint8_t* t) // B, G, R, A
    {
        Canvas c{w, h, std::vector<Px>(size_t(w) * h)};
        for (size_t i = 0; i < c.px.size(); i++)
            c.px[i] = {t[i * 4 + 2] / 255.0f, t[i * 4 + 1] / 255.0f, t[i * 4 + 0] / 255.0f, t[i * 4 + 3] / 255.0f};
        return c;
    }
    std::vector<uint8_t> ToTexels(const Canvas& c)
    {
        std::vector<uint8_t> t(c.px.size() * 4);
        auto q = [](float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        for (size_t i = 0; i < c.px.size(); i++)
        {
            t[i * 4 + 0] = q(c.px[i].b);
            t[i * 4 + 1] = q(c.px[i].g);
            t[i * 4 + 2] = q(c.px[i].r);
            t[i * 4 + 3] = q(c.px[i].a);
        }
        return t;
    }

    // Shapes: distance from a point to a stroke's centre line.
    struct V2
    {
        float x, y;
    };
    float SegmentDistance(V2 p, V2 a, V2 b)
    {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
        return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
    }
    // An arc of centre c and radius r from angle a0 to a1 (degrees, y up, a0 > a1: clockwise).
    float ArcDistance(V2 p, V2 c, float r, float a0, float a1)
    {
        const float rad = 3.14159265f / 180.0f;
        float a = std::atan2(-(p.y - c.y), p.x - c.x) / rad;
        while (a < a1)
            a += 360.0f;
        if (a <= a0)
            return std::fabs(std::hypot(p.x - c.x, p.y - c.y) - r);
        const V2 e0{c.x + r * std::cos(a0 * rad), c.y - r * std::sin(a0 * rad)};
        const V2 e1{c.x + r * std::cos(a1 * rad), c.y - r * std::sin(a1 * rad)};
        return std::min(std::hypot(p.x - e0.x, p.y - e0.y), std::hypot(p.x - e1.x, p.y - e1.y));
    }

    // Draws a stroked shape (distance function in pixels) in `fill` with a black outline, the
    // way the title's letters are drawn; 4 x 4 samples a pixel. Only within `limit` of centre
    // (pixels; 0 = anywhere).
    template <typename Distance>
    void Stroke(Canvas& c, Distance distance, float half_width, float outline, Px fill, V2 centre = {}, float limit = 0.0f)
    {
        for (int y = 0; y < int(c.h); y++)
            for (int x = 0; x < int(c.w); x++)
            {
                if (limit > 0.0f && std::hypot(x + 0.5f - centre.x, y + 0.5f - centre.y) > limit)
                    continue;
                float in_fill = 0, in_outline = 0;
                for (int sy = 0; sy < 4; sy++)
                    for (int sx = 0; sx < 4; sx++)
                    {
                        const float d = distance(V2{x + (sx + 0.5f) / 4.0f, y + (sy + 0.5f) / 4.0f});
                        in_fill += d < half_width ? 1.0f : 0.0f;
                        in_outline += d < half_width + outline ? 1.0f : 0.0f;
                    }
                in_fill /= 16.0f, in_outline /= 16.0f;
                if (in_outline <= 0.0f)
                    continue;
                Px& p = c.at(x, y);
                const float black = in_outline - in_fill, keep = 1.0f - in_outline;
                p.r = p.r * keep + fill.r * in_fill + 0.02f * black;
                p.g = p.g * keep + fill.g * in_fill + 0.02f * black;
                p.b = p.b * keep + fill.b * in_fill + 0.02f * black;
                p.a = std::max(p.a, in_outline);
            }
    }

    // The symbols' colours, as the DualShock / DualSense face buttons have them.
    Px SymbolColour(ButtonGlyphs::Kind kind)
    {
        switch (kind)
        {
        case ButtonGlyphs::Kind::FaceA: return {0.48f, 0.64f, 0.96f, 1}; // cross
        case ButtonGlyphs::Kind::FaceB:
        case ButtonGlyphs::Kind::HaloB: return {0.96f, 0.34f, 0.36f, 1}; // circle
        case ButtonGlyphs::Kind::FaceX:
        case ButtonGlyphs::Kind::HaloX: return {0.94f, 0.47f, 0.84f, 1}; // square
        default: return {0.27f, 0.84f, 0.64f, 1};                      // triangle
        }
    }

    // A ball (face or halo): graphite with the ball's own shading, the letter painted out, the
    // symbol drawn in its place, a glow around it recoloured.
    void Ball(Canvas& c, ButtonGlyphs::Kind kind)
    {
        // The coloured pixels (ball, and a halo's glow; not the grey drop shadow) give the centre.
        int x0 = int(c.w), y0 = int(c.h), x1 = -1, y1 = -1;
        std::vector<float> lums;
        for (int y = 0; y < int(c.h); y++)
            for (int x = 0; x < int(c.w); x++)
            {
                const Px& p = c.at(x, y);
                if (p.a > 0.8f && Saturation(p) > 0.35f && std::max({p.r, p.g, p.b}) > 0.35f)
                {
                    x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
                    lums.push_back(Luma(p));
                }
            }
        if (x1 < 0)
            return;
        const V2 centre{(x0 + x1 + 1) * 0.5f, (y0 + y1 + 1) * 0.5f};
        const float half = std::max(x1 - x0 + 1, y1 - y0 + 1) * 0.5f;
        std::sort(lums.begin(), lums.end());
        const float reference = std::max(lums[lums.size() * 9 / 10], 0.05f);
        // The ball's edge. A face ball (on a transparent field with a drop shadow) ends at its
        // outermost opaque ring. A halo's ball sits in an opaque glow: its edge is its dark rim,
        // the outermost ring that is nearly black, failing that the darkest ring.
        const bool halo = kind == ButtonGlyphs::Kind::HaloB || kind == ButtonGlyphs::Kind::HaloX;
        float radius = half, darkest = 1e9f, rim = 0.0f, opaque = 0.0f;
        for (float r = 0.45f * half; r <= 1.15f * half; r += 0.25f)
        {
            float sum = 0;
            int n = 0, all = 0;
            for (int y = 0; y < int(c.h); y++)
                for (int x = 0; x < int(c.w); x++)
                    if (std::fabs(std::hypot(x + 0.5f - centre.x, y + 0.5f - centre.y) - r) < 0.5f)
                    {
                        all++;
                        if (c.at(x, y).a > 0.5f)
                            sum += Luma(c.at(x, y)), n++;
                    }
            if (all == 0 || n * 10 < all * 9)
                continue;
            opaque = r;
            const float mean = sum / float(n);
            if (mean < darkest)
                darkest = mean, radius = r;
            if (mean < 0.3f * reference)
                rim = r;
        }
        if (!halo && opaque > 0.0f)
            radius = opaque;
        else if (rim > 0.0f)
            radius = rim;
        const float inner = radius - 1.5f;
        auto dist = [&](int x, int y) { return std::hypot(x + 0.5f - centre.x, y + 0.5f - centre.y); };
        // The letter: dark, inside the rim, grown by a pixel for its soft edge.
        std::vector<uint8_t> letter(c.px.size(), 0);
        for (int y = 0; y < int(c.h); y++)
            for (int x = 0; x < int(c.w); x++)
                if (dist(x, y) < inner && Luma(c.at(x, y)) < 0.4f * reference)
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++)
                        {
                            const int u = x + dx, v = y + dy;
                            if (u >= 0 && v >= 0 && u < int(c.w) && v < int(c.h) && dist(u, v) < inner)
                                letter[size_t(v) * c.w + u] = 1;
                        }
        // The ball's tone (brightness relative to its colour), the letter's pixels given the
        // mean tone of the rest of their row.
        std::vector<float> tone(c.px.size(), 0.0f);
        for (int y = 0; y < int(c.h); y++)
        {
            float sum = 0;
            int n = 0;
            for (int x = 0; x < int(c.w); x++)
                if (dist(x, y) < inner && !letter[size_t(y) * c.w + x])
                    sum += Luma(c.at(x, y)) / reference, n++;
            const float row = n > 0 ? sum / float(n) : 0.6f;
            for (int x = 0; x < int(c.w); x++)
                tone[size_t(y) * c.w + x] = letter[size_t(y) * c.w + x] ? row : Luma(c.at(x, y)) / reference;
        }
        const Px colour = SymbolColour(kind);
        const float cmax = std::max({colour.r, colour.g, colour.b});
        for (int y = 0; y < int(c.h); y++)
            for (int x = 0; x < int(c.w); x++)
            {
                Px& p = c.at(x, y);
                const size_t i = size_t(y) * c.w + x;
                if (dist(x, y) <= radius + 1.0f)
                {
                    // Graphite: dark, with the ball's gloss kept as lighter grey.
                    const float t = std::max(tone[i], 0.0f);
                    const float g = std::clamp(0.06f + 0.42f * std::pow(t, 1.4f), 0.0f, 0.95f);
                    p.r = g, p.g = g, p.b = std::min(g * 1.06f, 1.0f);
                }
                else
                {
                    // Outside: a glow takes the symbol's colour (a grey shadow stays grey).
                    const float v = std::max({p.r, p.g, p.b}), s = Saturation(p);
                    p.r = v * (1 - s) + v * colour.r / cmax * s;
                    p.g = v * (1 - s) + v * colour.g / cmax * s;
                    p.b = v * (1 - s) + v * colour.b / cmax * s;
                }
            }
        // The symbol, in units of the ball's radius.
        const float R = radius, hw = 0.12f * R, outline = 1.3f;
        auto local = [&](V2 p) { return V2{(p.x - centre.x) / R, (p.y - centre.y) / R}; };
        switch (kind)
        {
        case ButtonGlyphs::Kind::FaceA: // cross
            Stroke(c, [&](V2 p) {
                const V2 q = local(p);
                return std::min(SegmentDistance(q, {-0.4f, -0.4f}, {0.4f, 0.4f}), SegmentDistance(q, {-0.4f, 0.4f}, {0.4f, -0.4f})) * R;
            }, hw, outline, colour, centre, inner);
            break;
        case ButtonGlyphs::Kind::FaceB:
        case ButtonGlyphs::Kind::HaloB: // circle
            Stroke(c, [&](V2 p) {
                const V2 q = local(p);
                return std::fabs(std::hypot(q.x, q.y) - 0.42f) * R;
            }, hw, outline, colour, centre, inner);
            break;
        case ButtonGlyphs::Kind::FaceX:
        case ButtonGlyphs::Kind::HaloX: // square
            Stroke(c, [&](V2 p) {
                const V2 q = local(p);
                const float s = 0.37f;
                const V2 k[4] = {{-s, -s}, {s, -s}, {s, s}, {-s, s}};
                float d = 1e9f;
                for (int e = 0; e < 4; e++)
                    d = std::min(d, SegmentDistance(q, k[e], k[(e + 1) % 4]));
                return d * R;
            }, hw, outline, colour, centre, inner);
            break;
        default: // triangle, its centre a little low so that it sits in the ball's middle
            Stroke(c, [&](V2 p) {
                const V2 q = local(p);
                const float r = 0.5f, oy = 0.08f;
                const V2 k[3] = {{0.0f, -r + oy}, {r * 0.866f, r * 0.5f + oy}, {-r * 0.866f, r * 0.5f + oy}};
                float d = 1e9f;
                for (int e = 0; e < 3; e++)
                    d = std::min(d, SegmentDistance(q, k[e], k[(e + 1) % 3]));
                return d * R;
            }, hw, outline, colour, centre, inner);
            break;
        }
    }

    // The trigger: "RT" -> "R2". The image is 64 x 64 with the T right of the R (columns from
    // 42 at the top bar, 46 below it, rows 11 to 38); its white and black pixels there are
    // cleared (the trigger's own tan shows between the letters and is kept), then a 2 is drawn
    // in the same lettering. Positions scale with the image.
    void Trigger(Canvas& c)
    {
        const float s = c.w / 64.0f;
        for (int y = 0; y < int(c.h); y++)
            for (int x = 0; x < int(c.w); x++)
            {
                const float fx = x / s, fy = y / s;
                if (fy < 11.0f || fy > 38.5f || fx < (fy < 18.0f ? 42.0f : 46.0f))
                    continue;
                Px& p = c.at(x, y);
                const bool tan = Saturation(p) > 0.12f && Luma(p) > 0.2f && Luma(p) < 0.9f;
                if (!tan)
                    p = {};
            }
        const V2 arc_c{53.5f * s, 19.5f * s};
        const float arc_r = 6.0f * s;
        const float rad = 3.14159265f / 180.0f;
        const V2 arc_end{arc_c.x + arc_r * std::cos(-35.0f * rad), arc_c.y + arc_r * std::sin(35.0f * rad)};
        const V2 foot{46.8f * s, 33.5f * s}, base_end{61.0f * s, 33.5f * s};
        Stroke(c, [&](V2 p) {
            return std::min({ArcDistance(p, arc_c, arc_r, 165.0f, -35.0f), SegmentDistance(p, arc_end, foot),
                             SegmentDistance(p, foot, base_end)});
        }, 2.6f * s, 1.6f * s, Px{0.97f, 0.97f, 0.97f, 1});
    }
}

bool ButtonGlyphs::DecodePng(const std::vector<uint8_t>& file, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba,
                             std::string& error)
{
    static constexpr uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (file.size() < 33 || std::memcmp(file.data(), kSignature, 8) != 0 || std::memcmp(file.data() + 12, "IHDR", 4) != 0)
        return error = "not a PNG", false;
    width = Be32(&file[16]), height = Be32(&file[20]);
    if (file[24] != 8 || file[25] != 6 || file[28] != 0 || width == 0 || height == 0 || width > 4096 || height > 4096)
        return error = "not an 8-bit RGBA PNG without interlacing", false;
    std::vector<uint8_t> idat;
    for (size_t p = 8; p + 12 <= file.size();)
    {
        const uint32_t length = Be32(&file[p]);
        if (p + 12 + size_t(length) > file.size())
            return error = "truncated chunk", false;
        if (std::memcmp(&file[p + 4], "IDAT", 4) == 0)
            idat.insert(idat.end(), file.begin() + ptrdiff_t(p + 8), file.begin() + ptrdiff_t(p + 8 + length));
        p += 12 + size_t(length);
    }
    const size_t stride = size_t(width) * 4;
    std::vector<uint8_t> raw(height * (stride + 1));
    uLongf raw_size = uLongf(raw.size());
    if (uncompress(raw.data(), &raw_size, idat.data(), uLong(idat.size())) != Z_OK || raw_size != raw.size())
        return error = "image data does not inflate to the image's size", false;
    rgba.assign(height * stride, 0);
    for (uint32_t y = 0; y < height; y++)
    {
        const uint8_t filter = raw[y * (stride + 1)];
        const uint8_t* in = &raw[y * (stride + 1) + 1];
        uint8_t* out = &rgba[y * stride];
        const uint8_t* up = y > 0 ? out - stride : nullptr;
        for (size_t i = 0; i < stride; i++)
        {
            const int a = i >= 4 ? out[i - 4] : 0, b = up != nullptr ? up[i] : 0, c = (i >= 4 && up != nullptr) ? up[i - 4] : 0;
            int v = in[i];
            switch (filter)
            {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4:
            {
                const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default: return error = "unknown row filter", false;
            }
            out[i] = uint8_t(v);
        }
    }
    return true;
}

bool ButtonGlyphs::ReadPackage(const std::vector<uint8_t>& file, std::unordered_map<std::string, std::vector<uint8_t>>& out,
                               std::string& error)
{
    if (file.size() < 22 || std::memcmp(file.data(), "XUIZ", 4) != 0)
        return error = "not an XUIZ package", false;
    const uint32_t directory_size = Be32(&file[16]);
    const uint32_t count = uint32_t(file[20]) << 8 | file[21];
    const size_t base = 0x16 + size_t(directory_size);
    size_t p = 22;
    for (uint32_t i = 0; i < count; i++)
    {
        if (p + 9 > file.size())
            return error = "truncated directory", false;
        const uint32_t size = Be32(&file[p]), offset = Be32(&file[p + 4]);
        const uint8_t length = file[p + 8];
        if (p + 9 + 2 * size_t(length) > file.size())
            return error = "truncated directory", false;
        std::string name;
        for (uint8_t k = 0; k < length; k++)
            name.push_back(char(file[p + 9 + 2 * k + 1])); // UTF-16BE; the names are ASCII
        p += 9 + 2 * size_t(length);
        if (base + offset + size > file.size())
            return error = "a file runs past the package's end", false;
        out[name].assign(file.begin() + ptrdiff_t(base + offset), file.begin() + ptrdiff_t(base + offset + size));
    }
    return true;
}

bool ButtonGlyphs::Load(const std::filesystem::path& package)
{
    std::ifstream in(package, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::unordered_map<std::string, std::vector<uint8_t>> files;
    std::string error;
    if (file.empty() || !ReadPackage(file, files, error))
    {
        LOG_GPU(WARN, "Button prompts: %s could not be read (%s); the Xbox prompts stay", package.string().c_str(),
                file.empty() ? "no file" : error.c_str());
        return false;
    }
    int found = 0;
    for (const Source& s : kSources)
    {
        const auto it = files.find(s.file);
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> rgba;
        if (it == files.end() || !DecodePng(it->second, w, h, rgba, error))
        {
            LOG_GPU(WARN, "Button prompts: %s %s", s.file, it == files.end() ? "is not in the package" : error.c_str());
            continue;
        }
        for (size_t i = 0; i < rgba.size(); i += 4)
            std::swap(rgba[i], rgba[i + 2]); // as XUI uploads it: B, G, R, A
        m_by_hash[{XXH3_64bits(rgba.data(), rgba.size()), w << 16 | h}] = s.kind;
        found++;
    }
    LOG_GPU(INFO, "Button prompts: %d of %zu images found in %s", found, std::size(kSources), package.filename().string().c_str());
    return found > 0;
}

bool ButtonGlyphs::Match(uint32_t width, uint32_t height, uint64_t hash, Kind& kind) const
{
    const auto it = m_by_hash.find({hash, width << 16 | height});
    if (it == m_by_hash.end())
        return false;
    kind = it->second;
    return true;
}

const MaterialOverrides::Image& ButtonGlyphs::PlayStation(Kind kind, Rhi::Format format, uint32_t width, uint32_t height,
                                                         const uint8_t* texels)
{
    const Key key{XXH3_64bits(texels, size_t(width) * height * 4), width << 16 | height};
    auto it = m_made.find(key);
    if (it == m_made.end())
    {
        Image made = Generate(kind, width, height, texels);
        MaterialOverrides::Image image;
        image.format = format;
        image.width = width, image.height = height;
        image.row_pitch = width * 4;
        image.data = std::move(made.texels);
        it = m_made.emplace(key, std::move(image)).first;
        LOG_GPU(INFO, "Button prompts: PlayStation %s drawn (%ux%u)", Name(kind), width, height);
    }
    return it->second;
}

ButtonGlyphs::Image ButtonGlyphs::Generate(Kind kind, uint32_t width, uint32_t height, const uint8_t* texels)
{
    Canvas c = FromTexels(width, height, texels);
    if (kind == Kind::Trigger)
        Trigger(c);
    else
        Ball(c, kind);
    return {width, height, ToTexels(c)};
}

const char* ButtonGlyphs::Name(Kind kind)
{
    switch (kind)
    {
    case Kind::FaceA: return "cross (A)";
    case Kind::FaceB: return "circle (B)";
    case Kind::FaceX: return "square (X)";
    case Kind::FaceY: return "triangle (Y)";
    case Kind::HaloB: return "circle, focused (B)";
    case Kind::HaloX: return "square, focused (X)";
    default: return "R2 (RT)";
    }
}
