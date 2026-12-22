#include "Archive.h"

#include <fstream>
#include <set>

namespace origo::capture
{
    namespace fs = std::filesystem;

    namespace detail
    {
        namespace
        {
            // Bound allocations before decoding untrusted files. The clear profile has five files.
            constexpr std::uintmax_t kMaxFileBytes = 16 * 1024 * 1024;
            constexpr std::uintmax_t kMaxJsonBytes = 256 * 1024;
            constexpr int kMaxJsonDepth = 32;
            constexpr char kHex[] = "0123456789abcdef";
        }

        std::string Sha256(std::string_view bytes)
        {
            std::string text;
            for (const auto byte : ComputeDigest(bytes))
            {
                text += kHex[byte >> 4];
                text += kHex[byte & 15];
            }
            return text;
        }

        Json Parse(std::string_view bytes)
        {
            std::vector<std::set<std::string>> keys;
            return Json::parse(bytes,
                               [&](int depth, Json::parse_event_t event, Json& value)
                               {
                                   Check(depth <= kMaxJsonDepth, "Excessive JSON nesting");
                                   if (event == Json::parse_event_t::object_start)
                                   {
                                       keys.emplace_back();
                                   }
                                   else if (event == Json::parse_event_t::key)
                                   {
                                       Check(keys.back().insert(value.get<std::string>()).second,
                                             "Duplicate JSON key");
                                   }
                                   else if (event == Json::parse_event_t::object_end)
                                   {
                                       keys.pop_back();
                                   }
                                   return true;
                               });
        }

        std::string ReadFileBytes(const fs::path& path)
        {
            Check(fs::is_regular_file(fs::symlink_status(path)),
                  "Missing or linked file: " + path.filename().string());
            const auto size = fs::file_size(path);
            const bool metadata = path.extension() == ".json" || path.extension() == ".pending";
            Check(size > 0 && size <= (metadata ? kMaxJsonBytes : kMaxFileBytes),
                  "Invalid file size");
            std::string bytes(static_cast<std::size_t>(size), '\0');
            std::ifstream stream(path, std::ios::binary);
            stream.exceptions(std::ios::failbit | std::ios::badbit);
            stream.read(bytes.data(), static_cast<std::streamsize>(size));
            Check(stream.peek() == std::char_traits<char>::eof(), "File grew during read");
            return bytes;
        }
    }
}
