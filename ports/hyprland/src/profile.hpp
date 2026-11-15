#pragma once

#include <cstdint>
#include <string>

namespace ultrabolic {

    // Opt-in render-path timings, enabled by ULTRABOLIC_PROFILE=1. The timers
    // are per-call wall clock on the event loop thread, so they show where the
    // CPU time of one pass goes, not GPU time.
    enum class EProfileBucket : std::uint8_t {
        Mip,
        Transform,
        GridPass,
        GridBuild,
        HighlightBuild,
        Count,
    };

    bool        profileEnabled();
    std::string profileReport();
    void        profileReset();
    void        profileFrame();

    class CProfileScope {
      public:
        explicit CProfileScope(EProfileBucket bucket);
        ~CProfileScope();

        CProfileScope(const CProfileScope&)            = delete;
        CProfileScope& operator=(const CProfileScope&) = delete;

      private:
        EProfileBucket m_bucket;
        std::uint64_t  m_start  = 0;
        bool           m_active = false;
    };

}
