#pragma once
#include <filesystem>
#include <string>

namespace lens {

// Unpacks a zip into a folder. It comes from somebody else, so nothing in it can write outside of the folder, or fill the
// disk. Returns the error, or an empty string; after an error some of the files may be there.
std::string unzip(const std::filesystem::path& zip, const std::filesystem::path& folder);

// Packs a folder, which is in the zip as well, together with all that is in it except hidden files and those whose name
// begins with a dot, such as .git. Returns the error, or an empty string; the zip is only there if there was none.
std::string make_zip(const std::filesystem::path& folder, const std::filesystem::path& zip);

}  // namespace lens
