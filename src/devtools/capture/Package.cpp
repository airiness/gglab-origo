#include "Archive.h"
#include "PathEncoding.h"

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
            constexpr std::string_view kClear = "offscreen-clear/1";
            constexpr std::string_view kMeasurement = "measurement-window/1";
            constexpr std::string_view kSnapshot = "execution-snapshot/1";
            constexpr std::string_view kSceneSnapshot = "execution-snapshot/2";
            constexpr std::string_view kDetailed = "viewer-detailed/1";
            // The fixed inventory bounds total payload as well as individual allocations.
            constexpr std::uintmax_t kMaxPayloadBytes = 16 * 1024 * 1024;
            constexpr std::uintmax_t kMaxMetadataBytes = 256 * 1024;
            constexpr int kMaxJsonDepth = 32;
            constexpr std::size_t kMaxJsonValues = 1'000'000;
            constexpr char kHex[] = "0123456789abcdef";
        }

        std::string Sha256(std::string_view bytes)
        {
            std::string text;
            text.reserve(64);
            for (const auto byte : ComputeDigest(bytes))
            {
                text += kHex[byte >> 4];
                text += kHex[byte & 15];
            }
            return text;
        }

        Json Parse(std::string_view bytes)
        {
            Check(bytes.find('\0') == std::string_view::npos && !bytes.starts_with("\xEF\xBB\xBF"),
                  "Invalid JSON encoding");
            std::vector<std::set<std::string>> keys;
            std::size_t values = 0;
            return Json::parse(
                bytes,
                [&](int depth, Json::parse_event_t event, Json& value)
                {
                    const bool container = event == Json::parse_event_t::array_start ||
                                           event == Json::parse_event_t::object_start;
                    Check(!container || depth < kMaxJsonDepth, "Excessive JSON nesting");
                    if (container || event == Json::parse_event_t::value)
                    {
                        Check(++values <= kMaxJsonValues, "Too many JSON values");
                    }
                    if (event == Json::parse_event_t::object_start)
                    {
                        keys.emplace_back();
                    }
                    else if (event == Json::parse_event_t::key)
                    {
                        Check(keys.back().insert(value.get_ref<const std::string&>()).second,
                              "Duplicate JSON key");
                    }
                    else if (event == Json::parse_event_t::object_end)
                    {
                        keys.pop_back();
                    }
                    return true;
                });
        }

        static bool HasValidLinks(const fs::path& path, FileRole role)
        {
            const auto links = fs::hard_link_count(path);
            if (links == 1)
            {
                return true;
            }
            // Interruption can leave both names of the same manifest in this directory.
            const auto pending = path.parent_path() / "manifest.pending";
            return role == FileRole::Entry && links == 2 &&
                   fs::is_regular_file(fs::symlink_status(pending)) &&
                   fs::equivalent(path, pending);
        }

        std::string ReadFileBytes(const fs::path& path, FileRole role)
        {
            if (!fs::is_regular_file(fs::symlink_status(path)) || !HasValidLinks(path, role))
            {
                throw std::runtime_error("Missing or linked file: " + ToUtf8(path.filename()));
            }
            const auto size = fs::file_size(path);
            const bool payload = role == FileRole::ClearData || role == FileRole::Measurement;
            Check(size > 0 && size <= (payload ? kMaxPayloadBytes : kMaxMetadataBytes),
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
            Json manifest;
            if (package.profile == kClear)
            {
                manifest = DescribeClear(package);
            }
            else if (package.profile == kMeasurement)
            {
                manifest = DescribeMeasurement(package);
            }
            else if (package.profile == kSnapshot || package.profile == kSceneSnapshot)
            {
                manifest = DescribeSnapshot(package);
            }
            else
            {
                Check(package.profile == kDetailed, "Unsupported package profile");
                manifest = DescribeDetailed(package);
            }
            manifest["format"] = "origo.capture/1";
            manifest["profile"] = package.profile;
            manifest["packageId"] = package.id;
            manifest["cutoff"] = std::to_string(package.cutoff.value);
            manifest["run"] = {{"scope", package.run.scope}, {"id", package.run.id}};
            return manifest;
        }

        static Package Decode(const fs::path& root, const std::string& text)
        {
            const auto manifest = Parse(text);
            Check(manifest.at("format") == "origo.capture/1", "Unsupported package version");
            Package package;
            package.profile = manifest.at("profile").get<std::string>();
            package.id = manifest.at("packageId").get<std::string>();
            Check(package.id.size() == 32 &&
                      package.id.find_first_not_of(kHex) == std::string::npos,
                  "Invalid package ID");
            // Only the selected profile can name files. Never follow a manifest path.
            if (package.profile == kClear)
            {
                package.artifacts = LoadClear(root, {});
            }
            else if (package.profile == kMeasurement)
            {
                package.artifacts = LoadMeasurement(root / "measurement.json");
            }
            else if (package.profile == kSnapshot || package.profile == kSceneSnapshot)
            {
                package.artifacts.push_back(
                    LoadSnapshot(root / "execution.json", package.profile == kSceneSnapshot));
            }
            else
            {
                Check(package.profile == kDetailed, "Unsupported package profile");
                package.artifacts = LoadDetailed(root / "detailed.json");
            }
            Check(manifest.at("artifacts") == Inventory(package),
                  "Invalid artifact inventory or digest");
            const auto expected = Describe(package);
            // The original clear profile implies the domain and need not spell it out.
            Check(!manifest.contains("cutoffDomain") ||
                      manifest.at("cutoffDomain") == package.cutoff.domain,
                  "Invalid cutoff domain");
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
        package.profile = detail::kClear;
        package.artifacts = detail::LoadClear(source, recipe);
        return StagedPackage(std::move(package), destination);
    }

    StagedPackage StagedPackage::StageMeasurement(const fs::path& source,
                                                  const fs::path& destination)
    {
        Package package;
        package.profile = detail::kMeasurement;
        package.artifacts = detail::LoadMeasurement(source);
        return StagedPackage(std::move(package), destination);
    }

    StagedPackage StagedPackage::StageDetailed(const fs::path& source, const fs::path& destination)
    {
        Package package;
        package.profile = detail::kDetailed;
        package.artifacts = detail::LoadDetailed(source);
        return StagedPackage(std::move(package), destination);
    }

    StagedPackage StagedPackage::StageSnapshot(const ExecutionSnapshot& snapshot,
                                               const fs::path& destination)
    {
        Package package;
        package.profile = snapshot.scene ? detail::kSceneSnapshot : detail::kSnapshot;
        package.artifacts.push_back(detail::EncodeSnapshot(snapshot));
        return StagedPackage(std::move(package), destination);
    }

    StagedPackage::StagedPackage(Package package, const fs::path& destination)
        : m_Directory(fs::absolute(destination))
    {
        package.id = detail::NewId();
        auto manifest = detail::Describe(package);
        manifest["artifacts"] = detail::Inventory(package);
        m_Manifest = manifest.dump(2) + "\n";
        detail::Check(m_Manifest.size() <= detail::kMaxMetadataBytes,
                      "Manifest exceeds size limit");
        detail::Check(fs::create_directory(m_Directory), "Destination already exists");
        for (const auto& artifact : package.artifacts)
        {
            detail::WriteFileBytes(m_Directory / artifact.path, artifact.bytes);
        }
        detail::WriteFileBytes(m_Directory / "manifest.pending", m_Manifest);
    }

    void StagedPackage::Publish() const
    {
        const auto pending = m_Directory / "manifest.pending";
        detail::Check(fs::is_directory(fs::symlink_status(m_Directory)),
                      "Invalid staging directory");
        detail::Check(detail::ReadFileBytes(pending, detail::FileRole::Metadata) == m_Manifest,
                      "Staged manifest changed");
        (void)detail::Decode(m_Directory, m_Manifest);
        // A same-directory hard link is an atomic create-if-absent even on POSIX.
        fs::create_hard_link(pending, m_Directory / "manifest.json");
        std::error_code ignored;
        fs::remove(pending, ignored);
    }

    Package ReadPackage(const fs::path& directory)
    {
        detail::Check(fs::is_directory(fs::symlink_status(directory)), "Invalid archive directory");
        const auto bytes =
            detail::ReadFileBytes(directory / "manifest.json", detail::FileRole::Entry);
        auto package = detail::Decode(directory, bytes);
        package.manifestSha256 = detail::Sha256(bytes);
        return package;
    }
}
