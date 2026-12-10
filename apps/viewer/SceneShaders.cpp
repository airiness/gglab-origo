#include "SceneShaders.h"

#include <fstream>
#include <stdexcept>

namespace origo::viewer
{
    namespace
    {
        std::vector<std::byte> ReadShader(const std::filesystem::path& path)
        {
            std::ifstream stream(path, std::ios::binary | std::ios::ate);
            if (!stream)
            {
                throw std::runtime_error("cannot open required scene shader: " + path.string());
            }
            const auto length = static_cast<std::streamoff>(stream.tellg());
            if (length <= 0)
            {
                throw std::runtime_error("missing shader contents: " + path.string());
            }
            std::vector<std::byte> bytes(static_cast<size_t>(length));
            stream.seekg(0);
            if (!stream.read(reinterpret_cast<char*>(bytes.data()), length))
            {
                throw std::runtime_error("cannot read required scene shader: " + path.string());
            }
            return bytes;
        }
    }

    SceneShaders SceneShaders::Load(const std::filesystem::path& directory, bool includeView)
    {
        SceneShaders result{ReadShader(directory / "ClearSceneTable.orsc"),
                            ReadShader(directory / "ScatterSceneTable.orsc"),
                            ReadShader(directory / "ProbeScene.orsc")};
        if (includeView)
        {
            result.geometry = ReadShader(directory / "Geometry.orsc");
            result.composite = ReadShader(directory / "Composite.orsc");
        }
        return result;
    }
}
