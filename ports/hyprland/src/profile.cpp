#include "profile.hpp"

#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <string_view>

namespace ultrabolic {

    namespace {

        constexpr std::size_t BUCKETS = static_cast<std::size_t>(EProfileBucket::Count);
        constexpr auto        NAMES   = std::to_array<std::string_view>({"mip", "transform", "grid", "gridbuild", "highlightbuild"});
        static_assert(NAMES.size() == BUCKETS, "profile bucket names must match EProfileBucket");

        struct SAccum {
            std::uint64_t ns    = 0;
            std::uint64_t calls = 0;
        };

        std::array<SAccum, BUCKETS> g_accum;
        std::uint64_t               g_frames = 0;

        std::uint64_t nowNs() {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        std::size_t index(EProfileBucket bucket) {
            return static_cast<std::size_t>(bucket);
        }

    }

    bool profileEnabled() {
        static const bool ENABLED = [] {
            const char* value = std::getenv("ULTRABOLIC_PROFILE");
            return value && *value && std::string_view{value} != "0";
        }();
        return ENABLED;
    }

    CProfileScope::CProfileScope(EProfileBucket bucket) : m_bucket(bucket), m_active(profileEnabled()) {
        if (m_active)
            m_start = nowNs();
    }

    CProfileScope::~CProfileScope() {
        if (!m_active)
            return;
        auto& accum = g_accum[index(m_bucket)];
        accum.ns += nowNs() - m_start;
        accum.calls++;
    }

    std::string profileReport() {
        if (!profileEnabled())
            return "ultrabolic: profile disabled (set ULTRABOLIC_PROFILE=1 before loading)";
        std::string out = std::format("ultrabolic: profile renders={}", g_frames);
        for (std::size_t i = 0; i < BUCKETS; i++) {
            const auto&  accum      = g_accum[i];
            const double perCallUs  = accum.calls ? static_cast<double>(accum.ns) / (1.0e3 * accum.calls) : 0.0;
            out += std::format(" {}={:.3f}ms/{}calls/{:.1f}us", NAMES[i], static_cast<double>(accum.ns) / 1.0e6, accum.calls, perCallUs);
        }
        return out;
    }

    void profileReset() {
        g_accum = {};
        g_frames = 0;
    }

    void profileFrame() {
        if (profileEnabled())
            g_frames++;
    }

}
