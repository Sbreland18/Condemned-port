#include "shader_prebuild.h"

#include "game_archive.h"
#include "log.h"
#include "rhi.h"
#include "vfs.h"
#include "xenos_shader.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <string>

#include "host_os.h"

namespace
{
    constexpr uint32_t kLegacyPixelFlags = 0x102A0E00;
    constexpr uint32_t kMaxInterpolators = 16;

    uint32_t Be32(const uint8_t* p)
    {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    bool EndsWithNoCase(const std::string& s, const char* suffix)
    {
        const size_t n = strlen(suffix);
        return s.size() >= n && _stricmp(s.c_str() + s.size() - n, suffix) == 0;
    }

    struct PixelShader
    {
        std::vector<uint32_t> microcode; // host-order dwords, as the command processor reads them
        uint32_t interpolators = 1;      // declared by the container
    };

    // The pixel shaders of one shader library, by microcode (duplicates are kept once). The
    // containers are found as the command processor finds the xex's (IndexImageShaders), and
    // each must hold its shader description inside its header.
    void FindPixelShaders(const std::vector<uint8_t>& lib, std::map<std::vector<uint32_t>, uint32_t>& out)
    {
        for (size_t a = 0; a + 0x18 <= lib.size(); a += 4)
        {
            const uint8_t* p = lib.data() + a;
            if (Be32(p) != kLegacyPixelFlags)
                continue;
            const uint32_t header = Be32(p + 4), size = Be32(p + 8), desc = Be32(p + 0x14);
            if (header < 0x24 || header > 0x10000 || (header % 4) != 0 || size == 0 || size > 0x10000 || (size % 12) != 0 ||
                a + header + size > lib.size() || desc < 0x18 || desc + 0x14 > header)
                continue;
            std::vector<uint32_t> microcode(size / 4);
            for (size_t i = 0; i < microcode.size(); i++)
                microcode[i] = Be32(p + header + i * 4);
            const uint32_t declared = (Be32(p + desc + 0x10) >> 5) & 0x1F;
            uint32_t& count = out[std::move(microcode)];
            count = std::max({count, declared, 1u});
        }
    }
}

ShaderPrebuild::~ShaderPrebuild()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
}

void ShaderPrebuild::Start(Rhi::Device& device)
{
    m_thread = std::thread([this, &device] {
        HostOs::LowerCurrentThreadPriority();
        Run(device);
    });
}

void ShaderPrebuild::RunNow(Rhi::Device& device)
{
    m_now = true;
    Run(device);
}

void ShaderPrebuild::Run(Rhi::Device& device)
{
    const auto start = std::chrono::steady_clock::now();

    // The shader libraries: every *.ShaderLib00p in the archives in the game directory (a
    // loose file at the same path in the mods folder replaces it, as for the title).
    std::map<std::vector<uint32_t>, uint32_t> shaders;
    uint32_t libraries = 0;
    std::filesystem::path game_dir;
    if (!Vfs::Resolve("d:\\", game_dir))
        return;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(game_dir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!EndsWithNoCase(it->path().filename().string(), ".arch00"))
            continue;
        std::filesystem::path archive;
        if (!Vfs::Resolve("d:\\" + it->path().filename().string(), archive))
            continue;
        std::vector<GameArchive::Entry> entries;
        if (!GameArchive::List(archive, entries))
            continue;
        for (const GameArchive::Entry& e : entries)
        {
            if (!EndsWithNoCase(e.path, ".shaderlib00p"))
                continue;
            std::vector<uint8_t> bytes;
            std::filesystem::path loose;
            std::error_code fe;
            if (Vfs::Resolve("d:\\" + e.path, loose) && std::filesystem::is_regular_file(loose, fe))
            {
                std::ifstream in(loose, std::ios::binary);
                bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            else if (!GameArchive::Read(archive, e, bytes))
                continue;
            FindPixelShaders(bytes, shaders);
            libraries++;
        }
    }
    if (shaders.empty())
    {
        LOG_GPU(WARN, "Shader prebuild: no shader library found in %s; shaders are compiled when first drawn", game_dir.string().c_str());
        return;
    }

    // One job per pixel shader and interpolator count, shared by the workers.
    struct Job
    {
        const std::vector<uint32_t>* microcode;
        uint32_t interpolators;
    };
    std::vector<Job> jobs;
    for (const auto& [microcode, declared] : shaders)
        for (uint32_t n = 1; n <= std::min(declared, kMaxInterpolators); n++)
            jobs.push_back({&microcode, n});
    std::atomic<size_t> next{0};
    std::atomic<uint32_t> compiled{0}, failed{0};
    std::atomic<size_t> done{0};
    const size_t step = std::max<size_t>(1, jobs.size() / 20);
    if (m_now)
        LOG_GPU(INFO, "Shader prebuild progress: 0 of %zu", jobs.size());
    auto work = [&] {
        if (!m_now)
            HostOs::LowerCurrentThreadPriority();
        for (size_t i; !m_stop && (i = next.fetch_add(1)) < jobs.size();)
        {
            struct Progress
            {
                const ShaderPrebuild& self;
                std::atomic<size_t>& done;
                size_t step, total;
                ~Progress()
                {
                    const size_t n = ++done;
                    if (self.m_now && (n % step == 0 || n == total))
                        LOG_GPU(INFO, "Shader prebuild progress: %zu of %zu", n, total);
                }
            } progress{*this, done, step, jobs.size()};
            const Job& job = jobs[i];
            XenosShader::Translation translation;
            std::string error;
            const bool translated = XenosShader::Translate(job.microcode->data(), uint32_t(job.microcode->size()), true,
                                                           job.interpolators, 0xFF, translation, error);
            if (translated && device.PrecompileShader(translation.hlsl, true, error))
                compiled++;
            else if (!translated || !error.empty())
            {
                // Logged for the first few: the draw that uses one compiles it (and logs) itself.
                if (failed++ < 3)
                    LOG_GPU(INFO, "Shader prebuild: pixel shader (%zu dwords, %u interpolators) %s failed: %.300s",
                            job.microcode->size(), job.interpolators, translated ? "HLSL compilation" : "translation", error.c_str());
            }
        }
    };
    // Leave cores for the title's threads and the render thread.
    const uint32_t cores = std::max(1u, std::thread::hardware_concurrency());
    const uint32_t workers = m_now ? std::clamp(cores - 1, 1u, 16u) : std::clamp(cores / 2, 1u, 6u);
    std::vector<std::thread> threads;
    for (uint32_t i = 1; i < workers; i++)
        threads.emplace_back(work);
    work();
    for (std::thread& t : threads)
        t.join();
    if (m_stop)
        return;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    LOG_GPU(INFO, "Shader prebuild: %zu pixel shaders from %u shader librar%s, %zu variants: %u compiled now, %zu already cached, "
                  "%u failed; %.0f ms on %u threads",
            shaders.size(), libraries, libraries == 1 ? "y" : "ies", jobs.size(), compiled.load(),
            jobs.size() - compiled.load() - failed.load(), failed.load(), ms, workers);
}
