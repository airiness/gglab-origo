#include "Dispatch.h"

#include <cstdint>
#include <iostream>

namespace origo::hub
{
    int Dispatch(const ShowHub& show, const Launch& launch,
                 const std::function<bool()>& consumeQuit)
    {
        std::optional<LastRun> last;
        uint64_t sequence = 0;
        for (;;)
        {
            std::cout << "Hub run " << ++sequence << " begin Hub" << std::endl;
            const auto request = show(last);
            std::cout << "Hub run " << sequence << " end Hub" << std::endl;
            if (!request || consumeQuit())
            {
                return 0;
            }

            const char* name = ApplicationName(request->choice);
            std::cout << "Hub run " << ++sequence << " begin " << name << std::endl;
            last.emplace(*request, launch(*request));
            const auto& result = last->result;
            std::cout << "Hub run " << sequence << " end " << name << " exit=" << result.exitCode
                      << " threadQuit=" << result.threadQuit
                      << " cleanupFailed=" << result.cleanupFailed << " backend=" << result.backend
                      << " adapter=" << result.adapter;
            if (result.cancelled)
            {
                std::cout << " cancelled=1";
            }
            std::cout << std::endl;
            if (result.cleanupFailed)
            {
                std::cerr << "Hub stopped after " << name << " cleanup failed" << std::endl;
                return result.exitCode ? result.exitCode : 1;
            }
            if (result.threadQuit || consumeQuit())
            {
                return result.exitCode;
            }
        }
    }
}
