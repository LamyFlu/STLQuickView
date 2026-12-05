#pragma once

// Model loading for the viewer: STL, 3MF, OBJ and PLY. 3MF display colours are optional.

#include "mesh.h"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

struct IStream;

namespace model {
struct Part {
    std::wstring name;
    size_t first{}, count{};   // triangle range in Model::mesh.triangles
    stl::Point min{}, max{};   // bounds in normalised model space
    double size[3]{};          // X/Y/Z extent in file units
};

struct Model {
    stl::Mesh mesh;
    std::vector<Part> parts;   // at least one
    bool hasColor{};           // the file carries colour / material / texture data
    bool sliced{};             // the 3MF package also contains G-code
    std::wstring format;       // L"STL", L"3MF", L"OBJ" or L"PLY"
    std::wstring unit;         // e.g. L" mm" when the file states its unit, otherwise empty
};

// Picks the format from the extension, falling back to the file signature.
// `maxUnpacked` caps the total bytes a 3MF may inflate to (0 = the viewer's 1 GiB default).
// `limits` caps file size and face count; stl::TooLarge is thrown past them.
Model Load(const std::wstring& path, std::span<const char> bytes, uint64_t maxUnpacked = 0,
           stl::Limits limits = {}, bool loadColors = false);

// Returns the encoded bytes (PNG or JPEG) of the picture a 3MF carries for its first plate or
// for the whole package, or an empty string. Reads only the ZIP directory and that one image.
// `requested` is the thumbnail size Explorer asked for; small sizes prefer a small picture.
std::string ReadFirstPlateImage(IStream& stream, unsigned requested = 256);

// File-dialog filter (pairs of NUL-terminated strings) for the extensions the viewer accepts.
std::wstring DialogFilter();
}
