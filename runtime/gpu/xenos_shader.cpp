// XenosRecomp's headers expect its precompiled header (be<>, fmt, Windows/DXC headers).
#include <pch.h>
#include <shader_recompiler.h>

#include "xenos_shader.h"
#include "xenos_shader_common.h"

namespace XenosShader
{
    bool Translate(const uint32_t* microcode, uint32_t dwords, bool pixel, uint32_t interpolator_count,
                   uint32_t sv_pos_register, Translation& out, std::string& error)
    {
        out = {};
        std::vector<uint8_t> container;
        if (!buildMicrocodeShaderContainer(microcode, dwords, pixel, interpolator_count, sv_pos_register, container))
        {
            error = "microcode could not be wrapped in a container (control flow, or more than 16 vertex fetches)";
            return false;
        }
        if (!pixel && !findMicrocodeVertexFetches(microcode, dwords, out.vertex_fetches))
        {
            error = "vertex fetches could not be listed";
            return false;
        }
        if (!findMicrocodeTextureFetches(microcode, dwords, out.texture_fetches))
        {
            error = "texture fetches could not be listed";
            return false;
        }
        ShaderRecompiler recompiler;
        recompiler.pixelShaderConstantCount = 256;
        recompiler.recompile(container.data(), kXenosShaderCommon);
        out.hlsl = std::move(recompiler.out);
        return true;
    }
}
