#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace lens::mcp {

struct Area {  // parts of the picture, from 0 to 1
    double left = 0, top = 0, width = 1, height = 1;
};

// Films a window, also while others cover it, calls `begin` once the first picture is there, and gives one JPEG for each
// of the times: milliseconds, in rising order, since `started` first returned true. Throws std::runtime_error.
std::vector<std::string> film(HWND window, const std::vector<int>& times, const Area& area, const std::function<void()>& begin, const std::function<bool()>& started);

// A JPEG of a picture: blue, green and red of each pixel from the top. Throws std::runtime_error.
std::string jpeg(const std::string& pixels, unsigned width, unsigned height);

}  // namespace lens::mcp
