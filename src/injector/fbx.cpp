#include "injector/fbx.h"

#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <string_view>
#include <system_error>

#include "common/json.h"
#include "common/language.h"
#include "ufbx.h"

namespace lens {
namespace {

namespace fs = std::filesystem;

struct Vertex {
    float at[3], normal[3], uv[2];
    std::uint16_t bones[4];
    float weights[4];
};

struct Part {
    const ufbx_material* material = nullptr;
    const ufbx_node* owner = nullptr;  // null: the points are where they belong in the scene
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> corners;
};

std::string text(const fs::path& path) {
    const std::u8string s = path.u8string();
    return {s.begin(), s.end()};
}

fs::path path_of(ufbx_string s) {
    try {
        return fs::path(std::u8string(s.data, s.data + s.length));
    } catch (const std::system_error&) {
        return {};
    }
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

bool is_picture(const fs::path& path) {
    for (const wchar_t* known : {L".png", L".jpg", L".jpeg", L".tga", L".bmp", L".tif", L".tiff", L".dds", L".webp"})
        if (_wcsicmp(path.extension().c_str(), known) == 0) return true;
    return false;
}

// The pictures near a model. FBX files name them by their path on the computer of the author, so only the names help, and
// nothing outside of these folders is ever read.
std::vector<fs::path> pictures_near(const fs::path& fbx) {
    std::vector<fs::path> out;
    const auto look = [&](const fs::path& folder, int deep) {
        std::error_code error;
        int seen = 0;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end && ++seen < 20000; it.increment(error)) {
            if (it.depth() >= deep) it.disable_recursion_pending();
            std::error_code failed;
            if (is_picture(it->path()) && it->is_regular_file(failed)) out.push_back(it->path());
        }
    };
    look(fbx.parent_path(), 3);
    // Sketchfab and others put the model into "source" and the pictures into "textures" next to it.
    std::error_code error;
    for (fs::directory_iterator it(fbx.parent_path().parent_path(), error), end; !error && it != end; it.increment(error)) {
        std::wstring name = it->path().filename().wstring();
        for (wchar_t& c : name) c = static_cast<wchar_t>(std::towlower(c));
        std::error_code failed;
        if ((name.starts_with(L"texture") || name.starts_with(L"map") || name.starts_with(L"image")) && it->path() != fbx.parent_path() && it->is_directory(failed)) look(it->path(), 2);
    }
    return out;
}

// By its name, or else one of another format: many people convert them later.
const fs::path* find_picture(const std::vector<fs::path>& nearby, const fs::path& wanted) {
    for (const auto& p : nearby)
        if (_wcsicmp(p.filename().c_str(), wanted.filename().c_str()) == 0) return &p;
    for (const auto& p : nearby)
        if (!wanted.stem().empty() && _wcsicmp(p.stem().c_str(), wanted.stem().c_str()) == 0) return &p;
    return nullptr;
}

// Shapes for collisions, and simpler versions for far away, by the names that Unreal and Unity use.
bool is_helper(const ufbx_node* node) {
    std::string name(node->name.data, node->name.length);
    for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const char* start : {"UCX_", "UBX_", "USP_", "UCP_"})
        if (name.starts_with(start)) return true;
    const auto lod = name.rfind("_LOD");
    return lod != name.npos && lod + 5 == name.size() && name.back() >= '1' && name.back() <= '9';
}

const ufbx_skin_deformer* skin_of(const ufbx_node* node) {
    const ufbx_mesh* mesh = node->mesh;
    return mesh && mesh->skin_deformers.count && mesh->skin_deformers[0]->clusters.count && mesh->skin_deformers[0]->clusters.count < 65536 ? mesh->skin_deformers[0] : nullptr;
}

// The four strongest bones of a point.
void add_bones(const ufbx_skin_deformer* skin, std::uint32_t point, Vertex& v) {
    double sum = 0;
    if (point < skin->vertices.count) {
        const ufbx_skin_vertex& from = skin->vertices[point];
        const std::uint32_t count = std::min(from.num_weights, 4u);
        for (std::uint32_t i = 0; i < count; ++i) sum += skin->weights[from.weight_begin + i].weight;
        for (std::uint32_t i = 0; i < count && sum > 0; ++i) {
            v.bones[i] = static_cast<std::uint16_t>(skin->weights[from.weight_begin + i].cluster_index);
            v.weights[i] = static_cast<float>(skin->weights[from.weight_begin + i].weight / sum);
        }
    }
    if (!(sum > 0)) v.weights[0] = 1;
}

// `moving`: the points stay as the object has them, as it or its bones will move.
void add(const ufbx_node* node, std::vector<Part>& parts, bool moving) {
    const ufbx_mesh* mesh = node->mesh;
    const ufbx_skin_deformer* skin = moving ? skin_of(node) : nullptr;
    const ufbx_matrix place = skin ? ufbx_identity_matrix : moving ? node->geometry_to_node : mesh->skinned_is_local ? node->geometry_to_world : ufbx_identity_matrix;
    const ufbx_vertex_vec3 &points = moving ? mesh->vertex_position : mesh->skinned_position, &normals = moving ? mesh->vertex_normal : mesh->skinned_normal;
    const ufbx_matrix turn = ufbx_matrix_for_normals(&place);
    const bool mirror = ufbx_matrix_determinant(&place) < 0;
    std::vector<std::uint32_t> triangles(mesh->max_face_triangles * 3);
    for (const ufbx_mesh_part& piece : mesh->material_parts) {
        if (!piece.num_triangles) continue;
        const ufbx_material* material = piece.index < node->materials.count ? node->materials[piece.index] : piece.index < mesh->materials.count ? mesh->materials[piece.index] : nullptr;
        auto part = std::find_if(parts.begin(), parts.end(), [&](const Part& p) { return p.material == material && p.owner == (moving ? node : nullptr); });
        if (part == parts.end()) part = parts.insert(part, Part{material, moving ? node : nullptr, {}, {}});
        for (const std::uint32_t f : piece.face_indices) {
            const std::uint32_t count = ufbx_triangulate_face(triangles.data(), triangles.size(), mesh, mesh->faces[f]) * 3;
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t corner = triangles[mirror ? i - i % 3 + 2 - i % 3 : i];
                const ufbx_vec3 at = ufbx_transform_position(&place, ufbx_get_vertex_vec3(&points, corner));
                const ufbx_vec3 normal = ufbx_vec3_normalize(ufbx_transform_direction(&turn, ufbx_get_vertex_vec3(&normals, corner)));
                const ufbx_vec2 uv = mesh->vertex_uv.exists ? ufbx_get_vertex_vec2(&mesh->vertex_uv, corner) : ufbx_vec2{0, 1};
                Vertex v{};
                for (int k = 0; k < 3; ++k) {
                    v.at[k] = static_cast<float>(at.v[k]);
                    v.normal[k] = static_cast<float>(normal.v[k]);
                }
                if (v.normal[0] == 0 && v.normal[1] == 0 && v.normal[2] == 0) v.normal[1] = 1;
                v.uv[0] = static_cast<float>(uv.x);
                v.uv[1] = static_cast<float>(1 - uv.y);  // counted from the top in a GLB file
                if (skin) add_bones(skin, mesh->vertex_indices[corner], v);
                part->vertices.push_back(v);
            }
        }
    }
}

std::string number(double v) {
    char out[40];
    std::snprintf(out, sizeof(out), "%.9g", v);
    return out;
}

std::string bytes_of(const void* data, std::size_t size) { return {static_cast<const char*>(data), size}; }

class Writer {
public:
    void view(const std::string& bytes) {
        data_.resize((data_.size() + 3) / 4 * 4);
        views_ += (views_.empty() ? "" : ",") + std::string("{\"buffer\":0,\"byteOffset\":") + std::to_string(data_.size()) + ",\"byteLength\":" + std::to_string(bytes.size()) + "}";
        data_ += bytes;
        ++view_count_;
    }
    std::string accessor(const std::string& bytes, std::size_t count, int component, const char* type, const std::string& more = {}) {
        view(bytes);
        accessors_ += (accessors_.empty() ? "" : ",") + std::string("{\"bufferView\":") + std::to_string(view_count_ - 1) + ",\"componentType\":" + std::to_string(component) +
                      ",\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"" + more + "}";
        return std::to_string(accessor_count_++);
    }
    std::string image(const std::string& bytes) {
        view(bytes);
        const std::string at = std::to_string(image_count_++);
        images_ += (images_.empty() ? "" : ",") + std::string("{\"bufferView\":") + std::to_string(view_count_ - 1) + ",\"mimeType\":\"" + (bytes[0] == '\x89' ? "image/png" : "image/jpeg") + "\"}";
        textures_ += (textures_.empty() ? "" : ",") + std::string("{\"source\":") + at + "}";
        return at;
    }
    // `scene` has the nodes, meshes and what else there is.
    std::string file(const std::string& scene, const std::string& materials) {
        data_.resize((data_.size() + 3) / 4 * 4);
        std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"LudoLens\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}]," + scene + ",\"materials\":[" + materials + "]," + (images_.empty() ? "" : "\"images\":[" + images_ + "],\"textures\":[" + textures_ + "],") + "\"accessors\":[" + accessors_ +
                           "],\"bufferViews\":[" + views_ + "],\"buffers\":[{\"byteLength\":" + std::to_string(data_.size()) + "}]}";
        json.resize((json.size() + 3) / 4 * 4, ' ');
        std::string out = "glTF";
        const auto put = [&](std::size_t n) {
            const auto v = static_cast<std::uint32_t>(n);
            out.append(reinterpret_cast<const char*>(&v), 4);
        };
        put(2);
        put(12 + 8 + json.size() + 8 + data_.size());
        put(json.size());
        out += "JSON" + json;
        put(data_.size());
        out.append("BIN\0", 4);
        return out + data_;
    }
    std::size_t size() const { return data_.size(); }

private:
    std::string data_, views_, accessors_, images_, textures_;
    int view_count_ = 0, accessor_count_ = 0, image_count_ = 0;
};

std::string text(ufbx_string s) { return {s.data, s.length}; }

std::string list(const double* values, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) out += (i ? "," : "[") + number(values[i]);
    return out + "]";
}

void append(std::string& to, std::initializer_list<double> values) {
    for (const double v : values) {
        const auto f = static_cast<float>(v);
        to.append(reinterpret_cast<const char*>(&f), 4);
    }
}

bool close(ufbx_vec3 a, ufbx_vec3 b) {
    const double size = std::max({1e-6, std::abs(b.x) * 1e-5, std::abs(b.y) * 1e-5, std::abs(b.z) * 1e-5});
    return std::abs(a.x - b.x) <= size && std::abs(a.y - b.y) <= size && std::abs(a.z - b.z) <= size;
}
bool close(ufbx_quat a, ufbx_quat b) { return std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) > 1 - 1e-9; }

using Baked = std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)>;
struct Take {
    std::string name;
    Baked baked;
};

// The animations in which something moves, with keys between which one can go straight.
std::vector<Take> takes_of(const ufbx_scene* scene) {
    std::vector<Take> out;
    ufbx_bake_opts options{};
    options.trim_start_time = true;
    options.key_reduction_enabled = true;
    options.key_reduction_rotation = true;
    for (const ufbx_anim_stack* stack : scene->anim_stacks) {
        Baked baked(ufbx_bake_anim(scene, stack->anim, &options, nullptr), &ufbx_free_baked_anim);
        if (!baked) continue;
        const bool moves = std::any_of(baked->nodes.begin(), baked->nodes.end(), [&](const ufbx_baked_node& n) {
            const ufbx_transform& rest = scene->nodes[n.typed_id]->local_transform;
            return std::any_of(n.translation_keys.begin(), n.translation_keys.end(), [&](const ufbx_baked_vec3& k) { return !close(k.value, rest.translation); }) ||
                   std::any_of(n.rotation_keys.begin(), n.rotation_keys.end(), [&](const ufbx_baked_quat& k) { return !close(k.value, rest.rotation); }) ||
                   std::any_of(n.scale_keys.begin(), n.scale_keys.end(), [&](const ufbx_baked_vec3& k) { return !close(k.value, rest.scale); });
        });
        if (moves) out.push_back({text(stack->name), std::move(baked)});
    }
    return out;
}

std::string animations_of(const ufbx_scene* scene, const std::vector<Take>& takes, Writer& writer) {
    std::string out;
    for (const Take& take : takes) {
        std::string channels, samplers;
        int count = 0;
        const auto channel = [&](std::uint32_t node, const char* path, const auto& keys, const auto& rest, const auto& put) {
            // One key is enough for what does not change, and none for what is as it was.
            const bool still = std::all_of(keys.begin(), keys.end(), [&](const auto& k) { return close(k.value, keys[0].value); });
            if (!keys.count || (still && close(keys[0].value, rest))) return;
            const std::size_t used = still ? 1 : keys.count;
            std::string times, values;
            for (std::size_t i = 0; i < used; ++i) {
                append(times, {keys[i].time});
                put(values, keys[i].value);
            }
            const std::string in = writer.accessor(times, used, 5126, "SCALAR", ",\"min\":[" + number(static_cast<float>(keys[0].time)) + "],\"max\":[" + number(static_cast<float>(keys[used - 1].time)) + "]");
            const std::string to = writer.accessor(values, used, 5126, std::string_view(path) == "rotation" ? "VEC4" : "VEC3");
            channels += (count ? "," : "") + std::string("{\"sampler\":") + std::to_string(count) + ",\"target\":{\"node\":" + std::to_string(node) + ",\"path\":\"" + path + "\"}}";
            samplers += (count ? "," : "") + std::string("{\"input\":") + in + ",\"output\":" + to + "}";
            ++count;
        };
        const auto three = [](std::string& to, ufbx_vec3 v) { append(to, {v.x, v.y, v.z}); };
        for (const ufbx_baked_node& n : take.baked->nodes) {
            const ufbx_transform& rest = scene->nodes[n.typed_id]->local_transform;
            channel(n.typed_id, "translation", n.translation_keys, rest.translation, three);
            channel(n.typed_id, "rotation", n.rotation_keys, rest.rotation, [](std::string& to, ufbx_quat q) { append(to, {q.x, q.y, q.z, q.w}); });
            channel(n.typed_id, "scale", n.scale_keys, rest.scale, three);
        }
        out += (out.empty() ? "" : ",") + std::string("{\"name\":") + Json::quote(take.name) + ",\"channels\":[" + channels + "],\"samplers\":[" + samplers + "]}";
    }
    return out;
}

// All objects of the scene as they are inside each other, for those that move.
std::string moving_scene(const ufbx_scene* scene, const std::vector<Take>& takes, const std::map<const ufbx_node*, std::string>& primitives, Writer& writer) {
    std::string nodes, meshes, skins;
    int mesh_count = 0, skin_count = 0;
    for (const ufbx_node* n : scene->nodes) {
        const ufbx_transform& t = n->local_transform;
        nodes += (nodes.empty() ? "" : ",") + std::string("{\"name\":") + Json::quote(text(n->name)) + ",\"translation\":" + list(t.translation.v, 3) + ",\"rotation\":" + list(t.rotation.v, 4) + ",\"scale\":" + list(t.scale.v, 3);
        if (n->children.count) {
            nodes += ",\"children\":[";
            for (std::size_t i = 0; i < n->children.count; ++i) nodes += (i ? "," : "") + std::to_string(n->children[i]->typed_id);
            nodes += "]";
        }
        if (const auto it = primitives.find(n); it != primitives.end()) {
            meshes += (meshes.empty() ? "" : ",") + std::string("{\"primitives\":[") + it->second + "]}";
            nodes += ",\"mesh\":" + std::to_string(mesh_count++);
            if (const ufbx_skin_deformer* skin = skin_of(n)) {
                std::string binds, joints;
                for (const ufbx_skin_cluster* c : skin->clusters) {
                    const ufbx_matrix& m = c->geometry_to_bone;
                    for (const ufbx_vec3& v : m.cols) append(binds, {v.x, v.y, v.z, &v == &m.cols[3] ? 1.0 : 0.0});
                    joints += (joints.empty() ? "" : ",") + std::to_string(c->bone_node->typed_id);
                }
                skins += (skins.empty() ? "" : ",") + std::string("{\"joints\":[") + joints + "],\"inverseBindMatrices\":" + writer.accessor(binds, skin->clusters.count, 5126, "MAT4") + "}";
                nodes += ",\"skin\":" + std::to_string(skin_count++);
            }
        }
        nodes += "}";
    }
    return "\"nodes\":[" + nodes + "],\"meshes\":[" + meshes + "]," + (skins.empty() ? "" : "\"skins\":[" + skins + "],") + "\"animations\":[" + animations_of(scene, takes, writer) + "]";
}

}  // namespace

Converted fbx_to_glb(const fs::path& fbx, const fs::path& glb) {
    Converted out;
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1;
    options.generate_missing_normals = true;
    options.evaluate_skinning = true;
    options.clean_skin_weights = true;
    // Extra objects for the kinds of placement that GLB files do not have.
    options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_HELPER_NODES;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    options.index_error_handling = UFBX_INDEX_ERROR_HANDLING_CLAMP;
    ufbx_error error{};
    const std::string from = text(fbx);
    const std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(ufbx_load_file_len(from.data(), from.size(), &options, &error), &ufbx_free_scene);
    if (!scene) {
        out.error = std::string(tr("The file cannot be read: ", "无法读取这个文件：")) + std::string(error.description.data, error.description.length);
        return out;
    }
    const std::vector<Take> takes = takes_of(scene.get());
    std::vector<Part> parts;
    const auto usable = [](const ufbx_node* n) { return n->mesh && n->mesh->num_triangles; };
    const bool any = std::any_of(scene->nodes.begin(), scene->nodes.end(), [&](const ufbx_node* n) { return usable(n) && n->visible && !is_helper(n); });
    for (const ufbx_node* n : scene->nodes)
        if (usable(n) && (!any || (n->visible && !is_helper(n)))) add(n, parts, !takes.empty());
    if (parts.empty()) {
        out.error = tr("There is no 3D shape in this file; perhaps it only has an animation", "文件里没有三维模型，可能只有动画");
        return out;
    }

    Writer writer;
    std::string materials;
    std::map<const ufbx_node*, std::string> primitives;  // of each object
    const std::vector<fs::path> nearby = pictures_near(fs::absolute(fbx));
    std::map<std::string, std::string> done;  // by where the picture comes from: its number, or nothing
    for (Part& part : parts) {
        std::string pbr = "\"metallicFactor\":0";
        if (const ufbx_material* m = part.material) {
            const ufbx_material_map& colour = m->pbr.base_color.texture || m->pbr.base_color.has_value ? m->pbr.base_color : m->fbx.diffuse_color;
            const ufbx_texture* texture = colour.texture ? colour.texture : m->fbx.diffuse_color.texture;
            if (texture && texture->file_textures.count) texture = texture->file_textures[0];
            std::string image;
            if (texture) {
                fs::path name = path_of(texture->relative_filename.length ? texture->relative_filename : texture->filename);
                if (name.filename().empty()) name = path_of(texture->name);
                const fs::path* file = texture->content.size ? nullptr : find_picture(nearby, name);
                const std::string key = texture->content.size ? "in the file " + std::to_string(texture->element_id) : file ? text(*file) : "";
                if (const auto it = done.find(key); !key.empty() && it != done.end()) image = it->second;
                else {
                    const std::string bytes = png_or_jpg(texture->content.size ? bytes_of(texture->content.data, texture->content.size) : file ? read_file(*file) : std::string{});
                    if (!bytes.empty()) image = writer.image(bytes);
                    else if (const std::string missing = text(name.filename()); std::find(out.pictures.begin(), out.pictures.end(), missing) == out.pictures.end()) out.pictures.push_back(missing);
                    if (!key.empty()) done[key] = image;
                }
            }
            const double most = m->pbr.base_factor.has_value ? m->pbr.base_factor.value_real : 1;
            if (!image.empty()) pbr += ",\"baseColorTexture\":{\"index\":" + image + "}";
            else if (colour.has_value) {
                pbr += ",\"baseColorFactor\":[";
                for (int i = 0; i < 3; ++i) pbr += number(std::clamp(static_cast<double>(colour.value_vec4.v[i]) * most, 0.0, 1.0)) + ",";
                pbr += "1]";
            }
        }
        materials += (materials.empty() ? "" : ",") + std::string("{\"name\":") + Json::quote(part.material ? std::string(part.material->name.data, part.material->name.length) : "default") + ",\"pbrMetallicRoughness\":{" + pbr + "}}";

        // Corners that are the same in every way are one point.
        part.corners.resize(part.vertices.size());
        const ufbx_vertex_stream stream{part.vertices.data(), part.vertices.size(), sizeof(Vertex)};
        const std::size_t count = ufbx_generate_indices(&stream, 1, part.corners.data(), part.corners.size(), nullptr, &error);
        if (!count) {
            out.error = tr("Not enough memory for this model", "内存不够，无法转换这个模型");
            return out;
        }
        std::string at, normals, uvs, bones, weights;
        const bool skinned = part.owner && skin_of(part.owner);
        float low[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, high[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (std::size_t i = 0; i < count; ++i) {
            const Vertex& v = part.vertices[i];
            at += bytes_of(v.at, 12);
            normals += bytes_of(v.normal, 12);
            uvs += bytes_of(v.uv, 8);
            if (skinned) {
                bones += bytes_of(v.bones, 8);
                weights += bytes_of(v.weights, 16);
            }
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], v.at[k]);
                high[k] = std::max(high[k], v.at[k]);
            }
        }
        const auto three = [](const float* v) { return "[" + number(v[0]) + "," + number(v[1]) + "," + number(v[2]) + "]"; };
        const std::string a = writer.accessor(at, count, 5126, "VEC3", ",\"min\":" + three(low) + ",\"max\":" + three(high));
        const std::string b = writer.accessor(normals, count, 5126, "VEC3"), c = writer.accessor(uvs, count, 5126, "VEC2");
        const std::string d = writer.accessor(bytes_of(part.corners.data(), part.corners.size() * 4), part.corners.size(), 5125, "SCALAR");
        const std::string more = skinned ? ",\"JOINTS_0\":" + writer.accessor(bones, count, 5123, "VEC4") + ",\"WEIGHTS_0\":" + writer.accessor(weights, count, 5126, "VEC4") : "";
        std::string& all = primitives[part.owner];
        all += (all.empty() ? "" : ",") + std::string("{\"attributes\":{\"POSITION\":") + a + ",\"NORMAL\":" + b + ",\"TEXCOORD_0\":" + c + more + "},\"indices\":" + d + ",\"material\":" + std::to_string(&part - parts.data()) + "}";
        part.vertices = {};
        part.corners = {};
        if (writer.size() > std::size_t{1} << 30) {
            out.error = tr("The model is too large", "模型太大");
            return out;
        }
    }
    std::ofstream to(glb, std::ios::binary);
    to << writer.file(takes.empty() ? "\"nodes\":[{\"name\":" + Json::quote(text(fbx.stem())) + ",\"mesh\":0}],\"meshes\":[{\"primitives\":[" + primitives[nullptr] + "]}]"
                                    : moving_scene(scene.get(), takes, primitives, writer), materials);
    to.close();
    if (!to) out.error = tr("Cannot write the GLB file", "无法写入 GLB 文件");
    return out;
}

}  // namespace lens
