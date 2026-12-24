#include "Archive.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>

namespace origo::capture::detail
{
    namespace
    {
        // Field names and widths are shared by the two directions. Compare the
        // canonical re-encoding in DescribeSnapshot to reject extra fields and coercions.
        struct Fields
        {
            Json& json;
            bool reading;

            template <typename T> void operator()(const char* name, T& field)
            {
                Value(reading ? json.at(name) : json[name], field);
            }

            template <typename T> void Value(Json& node, std::optional<T>& value)
            {
                if (reading && !node.is_null())
                {
                    value.emplace();
                }
                if (value)
                {
                    Value(node, *value);
                }
            }

            template <typename T, size_t N> void Value(Json& node, std::array<T, N>& value)
            {
                if (reading)
                {
                    Check(node.is_array() && node.size() == N, "Wrong scene array width");
                }
                for (size_t i = 0; i < N; ++i)
                {
                    Value(reading ? node.at(i) : node[i], value[i]);
                }
            }

            template <typename State, size_t N>
            void Name(Json& node, State& value, const std::array<const char*, N>& names)
            {
                if (reading)
                {
                    const auto found = std::ranges::find(names, node.get<std::string>());
                    Check(found != names.end(), "Unknown scene state");
                    value = static_cast<State>(found - names.begin());
                }
                else
                {
                    node = names.at(static_cast<size_t>(value));
                }
            }

            void Value(Json& node, Delivery& value)
            {
                Name(node, value,
                     std::array{"not-selected", "budget-full", "pending", "available", "failed"});
            }

            void Value(Json& node, ResourceTarget& value)
            {
                Name(node, value, std::array{"none", "counts", "bucket", "append-counts"});
            }

            void Value(Json& node, uint64_t& value)
            {
                if (reading)
                {
                    const auto& text = node.get_ref<const std::string&>();
                    const auto end = text.data() + text.size();
                    const auto parsed = std::from_chars(text.data(), end, value);
                    Check(parsed.ec == std::errc{} && parsed.ptr == end, "Invalid scene decimal");
                }
                else
                {
                    node = std::to_string(value);
                }
            }

            template <typename T> void Value(Json& node, T& value)
            {
                if constexpr (std::is_same_v<T, uint32_t> || std::is_same_v<T, bool>)
                {
                    if (reading)
                    {
                        if constexpr (std::is_same_v<T, uint32_t>)
                        {
                            Check(node.is_number_unsigned() && node.get<uint64_t>() <= UINT32_MAX,
                                  "Invalid scene word");
                        }
                        node.get_to(value);
                    }
                    else
                    {
                        node = value;
                    }
                }
                else
                {
                    Fields child{node, reading};
                    Visit(child, value);
                }
            }
        };

        void Visit(Fields& field, GraphId& value)
        {
            field("run", value.run);
            field("operation", value.operation);
            field("graph", value.graph);
            field("submission", value.submission);
            field("point", value.point);
        }

        void Visit(Fields& field, Publication& value)
        {
            field("scene", value.scene);
            field("sequence", value.sequence);
            field("revision", value.revision);
        }

        void Visit(Fields& field, CommandKey& value)
        {
            field("index", value.index);
            field("pass", value.pass);
            field("program", value.program);
            field("variant", value.variant);
        }

        void Visit(Fields& field, BufferAccess& value)
        {
            field("access", value.access);
            field("resource", value.resource);
            field("input", value.input);
            field("output", value.output);
            field("producer", value.producer);
            field("offsetBytes", value.offsetBytes);
            field("sizeBytes", value.sizeBytes);
            field("strideBytes", value.strideBytes);
            field("kind", value.kind);
        }

        void Visit(Fields& field, WorkDispatch& value)
        {
            field("key", value.key);
            field("groups", value.groups);
            field("capacity", value.capacity);
            field("counts", value.counts);
        }

        void Visit(Fields& field, WorkCommands& value)
        {
            field("append", value.append);
            field("finalize", value.finalize);
            field("frustumCulling", value.frustumCulling);
            field("bucket", value.bucket);
        }

        void Visit(Fields& field, SectionDraw& value)
        {
            field("key", value.key);
            field("instanceSlot", value.instanceSlot);
            field("sectionIndex", value.sectionIndex);
            field("firstIndex", value.firstIndex);
            field("firstVertex", value.firstVertex);
            field("vertexCount", value.vertexCount);
            field("firstInstance", value.firstInstance);
            field("instanceCount", value.instanceCount);
            field("geometryData", value.geometryData);
        }

        void Visit(Fields& field, ObjectKey& value)
        {
            field("slot", value.slot);
            field("generation", value.generation);
        }

        void Visit(Fields& field, SectionBinding& value)
        {
            field("instance", value.instance);
            field("section", value.section);
            field("geometry", value.geometry);
            field("defaultMaterial", value.defaultMaterial);
            field("overrideMaterial", value.overrideMaterial);
            field("effectiveMaterial", value.effectiveMaterial);
        }

        void Visit(Fields& field, OverrideEdit& value)
        {
            field("revision", value.revision);
            field("previous", value.previous);
            field("binding", value.binding);
        }

        void Visit(Fields& field, MapUpload& value)
        {
            field("revision", value.revision);
            field("slot", value.slot);
            field("material", value.material);
            field("sizeBytes", value.sizeBytes);
        }

        void Visit(Fields& field, SectionInputs& value)
        {
            field("binding", value.binding);
            field("mapSlot", value.mapSlot);
            field("firstTriangle", value.firstTriangle);
            field("triangleCount", value.triangleCount);
            field("indices", value.indices);
            field("position", value.position);
            field("objectToWorld", value.objectToWorld);
            field("linearRgba", value.linearRgba);
            field("rasterEnabled", value.rasterEnabled);
            field("upload", value.upload);
        }

        void Visit(Fields& field, SectionCheck& value)
        {
            field("listIndex", value.listIndex);
            field("instance", value.instance);
            field("geometry", value.geometry);
            field("material", value.material);
            field("section", value.section);
            field("mapSlot", value.mapSlot);
            field("firstTriangle", value.firstTriangle);
            field("triangleCount", value.triangleCount);
            field("indices", value.indices);
            field("localPosition", value.localPosition);
            field("worldPosition", value.worldPosition);
        }

        void Visit(Fields& field, HeaderSample& value)
        {
            field("pass", value.pass);
            field("resource", value.resource);
            field("version", value.version);
            field("words", value.words);
        }

        void Visit(Fields& field, SceneResults& value)
        {
            field("counts", value.counts);
            field("before", value.before);
            field("after", value.after);
            field("check", value.check);
        }

        void Visit(Fields& field, SceneEvidence& value)
        {
            field("primary", value.primary);
            field("publication", value.publication);
            field("uploadCounts", value.uploadCounts);
            field("uploadBytes", value.uploadBytes);
            field("commands", value.commands);
            field("work", value.work);
            field("draw", value.draw);
            field("inputs", value.inputs);
            field("section", value.section);
            field("edit", value.edit);
            field("target", value.target);
            field("resource", value.resource);
            field("results", value.results);
        }
    }

    Json EncodeScene(SceneEvidence scene)
    {
        Json result;
        Fields fields{result, false};
        Visit(fields, scene);
        return result;
    }

    SceneEvidence DecodeScene(Json node)
    {
        SceneEvidence scene{};
        Fields fields{node, true};
        Visit(fields, scene);
        return scene;
    }
}
