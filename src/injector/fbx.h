#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace lens {

struct Converted {
    std::string error;                  // empty on success; UTF-8
    std::vector<std::string> pictures;  // names of those that were not found or cannot be read
};

// Writes the shape, the materials and the colour pictures of a model in an FBX file as a GLB file, the format that scripts
// read. Bones and animations are left out: a model with bones keeps the pose that the file shows. Needs COM.
Converted fbx_to_glb(const std::filesystem::path& fbx, const std::filesystem::path& glb);

// A PNG for the bytes of a picture, or the bytes themselves if they are a PNG or JPG. Empty if they cannot be read.
std::string png_or_jpg(std::string bytes);

}  // namespace lens
