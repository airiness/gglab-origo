#include "Archive.h"

#include <fstream>
#include <random>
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

        static void WriteFileBytes(const fs::path& path, const std::string& bytes)
        {
            std::ofstream stream;
            stream.exceptions(std::ios::failbit | std::ios::badbit);
            stream.open(path, std::ios::binary);
            stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            stream.close();
        }

        static std::string NewId()
        {
            std::random_device random;
            std::uniform_int_distribution<unsigned int> digit(0, 15);
            std::string id(32, '0');
            for (char& c : id)
            {
                c = kHex[digit(random)];
            }
            return id;
        }

        static Json Inventory(const Package& package)
        {
            Json entries = Json::array();
            for (const auto& file : package.artifacts)
            {
                entries.push_back({{"id", file.id},
                                   {"path", file.path},
                                   {"encoding", file.encoding},
                                   {"bytes", std::to_string(file.bytes.size())},
                                   {"sha256", Sha256(file.bytes)}});
            }
            return entries;
        }

        static Json Describe(Package& package)
        {
            Json manifest = DescribeClear(package);
            manifest["format"] = "origo.capture/1";
            manifest["packageId"] = package.id;
            manifest["cutoff"] = std::to_string(package.cutoff);
            manifest["run"] = {{"scope", "import"}, {"id", package.run}};
            return manifest;
        }

        static Package Decode(const fs::path& root, const std::string& text)
        {
            Check(fs::is_directory(fs::symlink_status(root)), "Invalid archive directory");
            auto manifest = Parse(text);
            Check(manifest.at("format") == "origo.capture/1" &&
                      manifest.at("profile") == "offscreen-clear/1",
                  "Unsupported package version or profile");
            Package package;
            package.id = manifest.at("packageId").get<std::string>();
            Check(package.id.size() == 32 &&
                      package.id.find_first_not_of(kHex) == std::string::npos,
                  "Invalid package ID");
            // Never open a name supplied by the manifest. This profile has a closed, flat inventory.
            package.artifacts = LoadClear(root, {});
            Check(manifest.at("artifacts") == Inventory(package),
                  "Invalid artifact inventory or digest");
            const auto expected = Describe(package);
            for (const auto& [key, value] : expected.items())
            {
                // dump preserves integer vs floating point distinctions in protocol fields.
                Check(manifest.at(key).dump() == value.dump(), "Package mismatch in " + key);
            }
            return package;
        }
    }

    StagedPackage StagedPackage::StageClear(const fs::path& source, const fs::path& recipe,
                                            const fs::path& destination)
    {
        detail::Check(!recipe.empty(), "A source recipe is required");
        Package package;
        package.id = detail::NewId();
        package.artifacts = detail::LoadClear(source, recipe);
        StagedPackage staged;
        auto manifest = detail::Describe(package);
        manifest["artifacts"] = detail::Inventory(package);
        staged.m_Manifest = manifest.dump(2) + "\n";
        staged.m_Directory = fs::absolute(destination);
        detail::Check(fs::create_directory(staged.m_Directory), "Destination already exists");
        for (const auto& artifact : package.artifacts)
        {
            detail::WriteFileBytes(staged.m_Directory / artifact.path, artifact.bytes);
        }
        detail::WriteFileBytes(staged.m_Directory / "manifest.pending", staged.m_Manifest);
        return staged;
    }

    void StagedPackage::Publish() const
    {
        const auto pending = m_Directory / "manifest.pending";
        detail::Check(detail::ReadFileBytes(pending) == m_Manifest, "Staged manifest changed");
        (void)detail::Decode(m_Directory, m_Manifest);
        // A same-directory hard link is an atomic create-if-absent even on POSIX.
        fs::create_hard_link(pending, m_Directory / "manifest.json");
        std::error_code ignored;
        fs::remove(pending, ignored);
    }

    Package ReadPackage(const fs::path& directory)
    {
        return detail::Decode(directory, detail::ReadFileBytes(directory / "manifest.json"));
    }
}
