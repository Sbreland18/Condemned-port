// Development option --dump-xui-schema NAMES@OUT: write the XUI class property tables.
//
// tools/xui_mod.py reads and rewrites the title's binary XUI scenes (.xur). A scene stores each
// element's properties as one block per class, base class first, and which properties a block
// holds is a bitmask over that class's property definitions, so the reader needs every class's
// definition table in the game's order. The tables live in the executable, not in the data, so
// this option asks the game for them:
//
//   1. tools/xui_mod.py names ARCHIVE > NAMES lists the strings of every scene's string table
//      (class names are among them; other strings simply are not found).
//   2. Run the game with --dump-xui-schema NAMES@OUT and leave it at the title menu.
//   3. tools/xui_mod.py schema OUT > tools/xui_schema.json.
//
// The class registry lookup is sub_82C85F20(r3 class name, UTF-16) -> class, or 0 if no class
// has that name. Class layout used: +24 property definitions, +28 their count, +32 base class.
// A definition is 48 bytes: +0 flags, +4 id, +8 offset, +16 name (UTF-16), +20 type,
// +40 callback that returns the nested definitions of a type-9 property (r3 = out count,
// returns the table). The probe runs on the first call of sub_82C944F8, which the title makes
// once its menu scene exists, so every class is registered by then; the original then runs.
// Scratch strings and stack for the calls go well below the caller's stack pointer.
#include "log.h"
#include "port_config.h"
#include <ppc_recomp_shared.h>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
extern "C" void __imp__sub_82C944F8(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C85F20(PPCContext& ctx, uint8_t* base);

static std::string Wide(uint32_t a, uint8_t* base)
{
    if (a < 0x40000000u || a >= 0xA0000000u) return {};
    std::string s;
    for (int i = 0; i < 64; i++)
    {
        const uint16_t c = PPC_LOAD_U16(a + 2 * i);
        if (c == 0) break;
        if (c < 32 || c > 126) return {};
        s += char(c);
    }
    return s.size() >= 2 ? s : std::string{};
}


static void DumpDefs(FILE* out, PPCContext& ctx, uint8_t* base, uint32_t defs, uint32_t count, int indent)
{
    for (uint32_t i = 0; i < count && i < 128; i++)
    {
        const uint32_t d = defs + 48 * i;
        fprintf(out, "%*sdef %u:", indent, "", i);
        for (int k = 0; k < 12; k++) fprintf(out, " %08X", PPC_LOAD_U32(d + 4 * k));
        fprintf(out, " name=%s\n", Wide(PPC_LOAD_U32(d + 16), base).c_str());
        const uint32_t cb = PPC_LOAD_U32(d + 40);
        if (PPC_LOAD_U32(d + 20) == 9 && cb != 0 && indent < 16)
        {
            PPCContext c = ctx;
            const uint32_t outp = uint32_t(ctx.r1.u64 - 0x1100);
            PPC_STORE_U32(outp, 0);
            c.r1.u64 = ctx.r1.u64 - 0x4000;
            c.r3.u64 = outp;
            PPCFunc* fn = PPC_LOOKUP_FUNC(base, cb);
            fn(c, base);
            fprintf(out, "%*snested %08X count %u\n", indent + 2, "", c.r3.u32, PPC_LOAD_U32(outp));
            DumpDefs(out, ctx, base, c.r3.u32, PPC_LOAD_U32(outp), indent + 4);
        }
    }
}

PPC_FUNC(sub_82C944F8)
{
    static std::atomic<bool> done{false};
    if (!Port::XuiSchemaDumpOut().empty() && !done.exchange(true))
    {
        FILE* out = nullptr;
        fopen_s(&out, Port::XuiSchemaDumpOut().c_str(), "w");
        std::ifstream names(Port::XuiSchemaDumpNames());
        if (!out || !names)
            LOG_PATCH(ERROR, "--dump-xui-schema: cannot open %s or %s",
                Port::XuiSchemaDumpNames().c_str(), Port::XuiSchemaDumpOut().c_str());
        std::set<uint32_t> seen;
        std::string n;
        const uint64_t sp = ctx.r1.u64;
        const uint32_t str = uint32_t(sp - 0x1000);
        while (out && std::getline(names, n))
        {
            for (size_t i = 0; i <= n.size(); i++)
                PPC_STORE_U16(str + 2 * uint32_t(i), i < n.size() ? uint16_t(n[i]) : 0);
            PPCContext c = ctx;
            c.r1.u64 = sp - 0x4000;
            c.r3.u64 = str;
            __imp__sub_82C85F20(c, base);
            uint32_t cls = c.r3.u32;
            if (cls == 0) continue;
            fprintf(out, "CLASS %s\n", n.c_str());
            for (int depth = 0; cls != 0 && depth < 16; depth++)
            {
                const uint32_t defs = PPC_LOAD_U32(cls + 24), count = PPC_LOAD_U32(cls + 28);
                fprintf(out, "  level %d cls %08X:", depth, cls);
                for (int k = 0; k < 10; k++) fprintf(out, " %08X", PPC_LOAD_U32(cls + 4 * k));
                for (int k = 0; k < 10; k++) { std::string w = Wide(PPC_LOAD_U32(cls + 4 * k), base); if (!w.empty()) fprintf(out, " name@%d=%s", 4 * k, w.c_str()); }
                fprintf(out, "\n");
                if (seen.insert(cls).second)
                    DumpDefs(out, ctx, base, defs, count, 4);
                cls = PPC_LOAD_U32(cls + 32);
            }
        }
        if (out) fclose(out);
        LOG_PATCH(INFO, "XUI schema: %zu classes written to %s", seen.size(), Port::XuiSchemaDumpOut().c_str());
    }
    __imp__sub_82C944F8(ctx, base);
}
