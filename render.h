#pragma once

// GPU back ends for the viewer. Direct3D 11 is the primary renderer; OpenGL is the fallback.
// Both draw the same Scene: a lit mesh over a gradient backdrop, an optional floor grid and
// optional X/Y/Z axes with labels.

#include "mesh.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace render {
// RGB bytes follow the position and normal. The fourth byte indicates an imported colour.
struct Vertex { stl::Point p, n; uint32_t color{}; };
static_assert(sizeof(Vertex) == 28);

struct ColorVertex { float x, y, z, r, g, b, a; };

struct Scene {
    stl::View view;
    bool perspective{};              // perspective camera, otherwise orthographic
    int width{}, height{};
    COLORREF background{}, model{};
    bool modelColors{};
    std::vector<ColorVertex> grid;   // line list in model space, empty when hidden
    bool axes{};
    stl::Point origin{};             // axis origin in model space
    float axisLength{};
    uint32_t first = 0, count = UINT32_MAX;   // vertex range to draw (one part, or everything)
    // Model placement applied before the view: p' = (p - offset) * scale. Used to show one part
    // on its own, centred and filling the view as if it had been opened alone.
    stl::Point offset{};
    float scale = 1;
};

class Renderer {
public:
    virtual ~Renderer() = default;
    // Takes ownership of the vertices; returns false if the GPU could not hold them.
    virtual bool Upload(std::vector<Vertex> vertices) = 0;
    virtual void Resize(int width, int height) = 0;
    // Blocks until the GPU can take another frame (at most one queued), so the frame about to
    // be drawn uses the newest input instead of piling up behind older frames.
    virtual void WaitForFrame() {}
    // Returns false when the device was lost and the renderer must be recreated.
    virtual bool Draw(const Scene& scene) = 0;
    virtual std::wstring Api() const = 0;       // "Direct3D 11" or "OpenGL"
    virtual std::wstring Adapter() const = 0;   // GPU name reported by the driver
    virtual bool Software() const = 0;          // WARP or the Windows GDI OpenGL
};

// Each returns nullptr when the API is unavailable. `allowSoftware` permits WARP / GDI OpenGL.
std::unique_ptr<Renderer> CreateD3D11(HWND window, bool allowSoftware);
std::unique_ptr<Renderer> CreateOpenGL(HWND window, bool allowSoftware);

// ---- Shared scene math -------------------------------------------------------------------

// Row-major matrices for row vectors (p * M). Eye space has x right, y up and z toward the
// viewer, with the camera at the origin and the model centre at (0, 0, -distance).
struct Matrices {
    float rotation[4][4];     // model -> eye directions (normals)
    float modelView[4][4];    // model -> eye, including the scene placement
    float projection[4][4];   // eye -> clip, depth in [0, 1] (Direct3D convention)
    float transform[4][4];    // model -> clip
};
Matrices SceneMatrices(const Scene& scene);
// Model point to normalised device coordinates (x, y in [-1, 1], depth in [0, 1]). Returns
// false when the point is behind the camera.
bool Project(const float transform[4][4], stl::Point p, float ndc[3]);

// Top and bottom colours of the backdrop gradient.
void Backdrop(COLORREF background, float top[3], float bottom[3]);

// Light rig shared by both back ends (eye-space directions, normalised).
struct Lighting {
    float key[3], fill[3];
    float keyDiffuse, keySpecular, fillDiffuse[3], ambient, shininess;
};
Lighting Lights();

inline constexpr float AxisColors[3][3] = {{0.94f, 0.36f, 0.36f}, {0.45f, 0.84f, 0.38f}, {0.36f, 0.58f, 1.f}};
inline constexpr wchar_t AxisNames[3] = {L'X', L'Y', L'Z'};
}
