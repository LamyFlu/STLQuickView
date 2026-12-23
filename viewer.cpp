#include "mesh.h"
#include "version.h"
#include "render.h"
#include "formats.h"
#include "strings.h"
#include <commdlg.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

// Common Controls 6: themed check boxes, combo boxes and buttons in the settings window.
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// Ask hybrid-graphics laptops for the discrete GPU from the first frame, instead of
// waiting for the NVIDIA/AMD driver to build an application profile.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace {
constexpr WORD OpenButton = 101, ResetButton = 102, SettingsButton = 104, AxesCommand = 105, GridCommand = 106,
               ConfirmButton = 108, CancelLoadButton = 109, LoadColorButton = 110,
               PerspectiveCommand = 111;
constexpr UINT_PTR AnimTimer = 107;
// Window title: the product name and the version from the VERSION file.
constexpr wchar_t AppTitle[] = L"STL Quick View " STLQV_VERSION_LABEL_WSTR;
constexpr UINT LoadDone = WM_APP + 1, RendererLost = WM_APP + 2;
constexpr double Pi = 3.141592653589793, HalfTurn = Pi, QuarterTurn = Pi / 2, FullTurn = 2 * Pi;

struct Unit { unsigned menu; const wchar_t* suffix; };
constexpr Unit Units[] = {
    {IDS_UNIT_MM, L" mm"}, {IDS_UNIT_CM, L" cm"}, {IDS_UNIT_M, L" m"}, {IDS_UNIT_IN, L" in"}, {IDS_UNIT_NONE, L""}
};

DWORD ReadSetting(const wchar_t* name, DWORD fallback) {
    DWORD value{}, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, stl::SettingsKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size)
        == ERROR_SUCCESS ? value : fallback;
}
void WriteSetting(const wchar_t* name, DWORD value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, stl::SettingsKey, name, REG_DWORD, &value, sizeof(value));
}

// Loading file colours automatically is set per format, each with its own value (off until
// checked). "AutoLoad3mfColors" keeps the name it had when only 3MF could load colours.
constexpr const wchar_t* ColorFormats[] = {L"3MF", L"STL", L"OBJ", L"PLY"};
constexpr const wchar_t* AutoColorSettings[] = {
    L"AutoLoad3mfColors", L"AutoLoadStlColors", L"AutoLoadObjColors", L"AutoLoadPlyColors"};
std::array<bool, 4> ReadAutoColors() {
    std::array<bool, 4> result{};
    for (size_t i = 0; i < result.size(); ++i) result[i] = ReadSetting(AutoColorSettings[i], 0) != 0;
    return result;
}
// Index into ColorFormats from the file extension, or -1.
int ColorFormat(const std::wstring& path) {
    auto extension = std::filesystem::path(path).extension().wstring();
    for (auto& c : extension) c = wchar_t(towupper(c));
    for (int i = 0; i < int(std::size(ColorFormats)); ++i)
        if (extension == std::wstring(L".") + ColorFormats[i]) return i;
    return -1;
}
constexpr wchar_t AppClass[] = L"StlQuickView.Window";
constexpr wchar_t CanvasClass[] = L"StlQuickView.Canvas";
constexpr wchar_t CubeClass[] = L"StlQuickView.Cube";
constexpr wchar_t SurfaceClass[] = L"StlQuickView.Surface";
constexpr wchar_t PartsClass[] = L"StlQuickView.Parts";
// Interface colours (2.0): chrome around the view, text, and a single amber accent - a hot
// nozzle - kept for the main action, the selection and keyboard focus. Set by ApplyTheme.
stl::Theme ui = stl::MakeTheme(stl::ThemeDark, 0);
// Text drawn on the 3D view, which may be lighter or darker than the chrome (custom background).
constexpr COLORREF PaperOnDark = RGB(236, 239, 242), PencilOnDark = RGB(150, 160, 172);
constexpr COLORREF InkOnLight = RGB(27, 32, 39), PencilOnLight = RGB(94, 104, 116);

struct LoadResult {
    std::atomic<bool> ready{};
    model::Model model;
    std::vector<render::Vertex> vertices;
    std::wstring error;
    // The file is over the normal limits: ask before loading it with the extended ones.
    bool tooLarge{};
    bool recolor{}, colorsRequested{};
    uint64_t faces{}, bytes{};
};

// Renderer preference, stored as the "Renderer" setting.
enum : UINT { RendererAuto = 0, RendererD3D11 = 1, RendererOpenGL = 2 };
struct RendererOption { const wchar_t* menu; };   // nullptr: IDS_RENDERER_AUTO
constexpr RendererOption RendererOptions[] = {
    {nullptr}, {L"Direct3D 11"}, {L"OpenGL"}
};

struct App {
    HWND window{}, canvas{}, surface{}, cube{}, parts{}, open{}, reset{}, settings{}, loadColor{};
    HFONT bodyFont{}, strongFont{}, titleFont{};
    HWND hotButton{};                  // button under the mouse
    HBRUSH panelBrush{};
    UINT dpi = 96;
    std::unique_ptr<render::Renderer> renderer;   // draws into `surface`; null means CPU fallback
    UINT rendererChoice = std::min<UINT>(ReadSetting(L"Renderer", RendererAuto), RendererOpenGL);
    bool gpuModel{};                   // the current model lives on the GPU
    stl::Mesh mesh;                    // triangles are freed once the GPU owns the geometry
    size_t faces{};
    std::vector<model::Part> partList; // at least one part once a model is loaded
    int selectedPart = -1;             // -1 shows every part
    bool hasColor{}, colorsLoaded{}, colorsRequested{}, colorError{}, sliced{};
    std::array<bool, 4> autoColors = ReadAutoColors();   // per ColorFormats entry
    std::wstring format, fileUnit;     // e.g. L"3MF", L" mm" (empty when the file has no unit)
    int partsScroll{}, partsHover = -2;   // -2: nothing hovered, -1: "全部顯示"
    stl::View view;
    stl::Palette palette = stl::ReadPalette();   // background: the theme's view colour
    UINT themeMode = stl::ReadThemeMode();
    COLORREF customBackground = stl::ReadCustomBackground();
    std::wstring path, filename, message, queued;
    uint64_t oversizeFaces{}, oversizeBytes{};   // behind the pending "load anyway?" prompt
    bool keepView{};                   // reload after a renderer switch keeps the camera
    HWND confirm{}, cancelLoad{};      // "load anyway" / "cancel" for oversized files
    bool confirmPending{};             // waiting for the user to confirm an oversized load
    bool extendedLoad{};               // the current file was loaded with the extended limits
    std::shared_ptr<LoadResult> loading;
    POINT last{};
    UINT drag{};
    bool showAxes = ReadSetting(L"ShowAxes", 1) != 0;
    bool showGrid = ReadSetting(L"ShowGrid", 1) != 0;
    bool perspective = ReadSetting(L"Perspective", 1) != 0;   // perspective camera (like Cura)
    UINT unit = std::min<UINT>(ReadSetting(L"Unit", 0), ARRAYSIZE(Units) - 1);
    stl::View animFrom, animTo;
    ULONGLONG animStart{};
    bool animating{};
    int hoverFace = -1;
    // View-cube drawing objects, created once (font creation is slow enough to stall dragging).
    std::unique_ptr<Gdiplus::FontFamily> cubeFamily;
    std::unique_ptr<Gdiplus::Font> cubeFont;
    std::unique_ptr<Gdiplus::StringFormat> cubeFormat;
    std::unique_ptr<Gdiplus::FontFamily> partsFamily;
    std::unique_ptr<Gdiplus::Font> partsFont, partsBold, partsSmall;
    HWND settingsWindow{};             // the settings window while it is open
    bool settingsRebuild{};            // recreate it (after a language change)
    int Px(int n) const { return MulDiv(n, dpi, 96); }
};

void LayoutParts(App& app);
void Retranslate(App& app);
void UpdateSettings(App& app);
void ApplyTheme(App& app);

// Read-only memory mapping of the whole file: no heap copy before parsing.
class MappedFile {
public:
    MappedFile(const std::wstring& path, uint64_t limit) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) throw std::runtime_error(lang::Utf8(IDS_ERR_OPEN));
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file, &length) || length.QuadPart < 0) throw std::runtime_error(lang::Utf8(IDS_ERR_READ_SIZE));
        if (uint64_t(length.QuadPart) > limit) throw stl::TooLarge(lang::Utf8(IDS_ERR_FILE_TOO_LARGE), 0, uint64_t(length.QuadPart));
        size = size_t(length.QuadPart);
        if (size == 0) return;
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) throw std::runtime_error(lang::Utf8(IDS_ERR_READ));
        view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (!view) throw std::runtime_error(lang::Utf8(IDS_ERR_READ));
    }
    ~MappedFile() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    std::span<const char> Bytes() const { return {static_cast<const char*>(view), view ? size : 0}; }

private:
    HANDLE file = INVALID_HANDLE_VALUE, mapping{};
    const void* view{};
    size_t size{};
};

std::vector<render::Vertex> BuildVertices(const stl::Mesh& mesh, COLORREF fallback) {
    fallback = stl::ShadeColor(fallback);   // OpenGL reads it per vertex; Direct3D uses the material
    std::vector<render::Vertex> vertices(mesh.triangles.size() * 3);
    render::Vertex* out = vertices.data();
    for (size_t i = 0; i < mesh.triangles.size(); ++i) {
        const auto& t = mesh.triangles[i];
        const float ax = t.b.x - t.a.x, ay = t.b.y - t.a.y, az = t.b.z - t.a.z;
        const float bx = t.c.x - t.a.x, by = t.c.y - t.a.y, bz = t.c.z - t.a.z;
        const float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
        const stl::Point n = length > 0 ? stl::Point{nx / length, ny / length, nz / length}
                                        : stl::Point{0, 0, 1};
        std::array<uint32_t, 3> colors{};
        if (!mesh.colors.empty()) colors = mesh.colors[i];
        *out++ = {t.a, n, colors[0] ? stl::ShadeColor(colors[0]) : fallback};
        *out++ = {t.b, n, colors[1] ? stl::ShadeColor(colors[1]) : fallback};
        *out++ = {t.c, n, colors[2] ? stl::ShadeColor(colors[2]) : fallback};
    }
    return vertices;
}

void ReadModel(const std::wstring& path, const std::shared_ptr<LoadResult>& result, HWND notify,
               bool extended, COLORREF fallback) noexcept {
    try {
        const stl::Limits limits = extended ? stl::ExtendedLimits : stl::Limits{};
        {
            const MappedFile file(path, limits.bytes);
            result->model = model::Load(path, file.Bytes(), 0, limits, result->colorsRequested);
        }
        if (result->model.sliced && result->model.mesh.triangles.empty())
            result->error = lang::Text(IDS_ERR_SLICED_ONLY);
        result->vertices = BuildVertices(result->model.mesh, fallback);
    } catch (const stl::TooLarge& error) {
        if (extended) {
            result->error = lang::Text(IDS_ERR_OVER_EXTENDED);
        } else {
            result->tooLarge = true;
            result->faces = error.faces;
            std::error_code ignored;
            result->bytes = std::filesystem::file_size(std::filesystem::path(path), ignored);
        }
    } catch (const std::bad_alloc&) {
        result->error = lang::Text(IDS_ERR_OUT_OF_MEMORY);
    } catch (const std::exception& error) {
        wchar_t detail[256]{};
        MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, detail, ARRAYSIZE(detail));
        result->error = detail;
    }
    result->ready.store(true, std::memory_order_release);
    PostMessageW(notify, LoadDone, 0, 0);
}

void ShowSurface(App& app) {
    if (app.surface) ShowWindow(app.surface, app.gpuModel ? SW_SHOWNA : SW_HIDE);
    // A Direct3D flip-model surface covers the view cube until the cube is put back on top.
    if (app.cube) SetWindowPos(app.cube, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Refresh(App& app) {
    InvalidateRect(app.window, nullptr, FALSE);
    InvalidateRect(app.canvas, nullptr, FALSE);
    if (app.surface) InvalidateRect(app.surface, nullptr, FALSE);
    InvalidateRect(app.cube, nullptr, FALSE);
}

// Repaints just the 3D view.
void RedrawModel(App& app) {
    InvalidateRect(app.gpuModel ? app.surface : app.canvas, nullptr, FALSE);
}

void DestroySurface(App& app) {
    app.renderer.reset();
    app.gpuModel = false;
    if (app.surface) DestroyWindow(app.surface);
    app.surface = nullptr;
}

// Builds the renderer, falling back in order. Each attempt gets a fresh child window, because
// an OpenGL pixel format can only be set once per window.
void CreateRenderer(App& app) {
    DestroySurface(app);
    struct Attempt { bool d3d, software; };
    std::vector<Attempt> order;
    if (app.rendererChoice == RendererOpenGL) order = {{false, false}, {true, false}, {false, true}, {true, true}};
    else if (app.rendererChoice == RendererD3D11) order = {{true, false}, {true, true}, {false, true}};
    else order = {{true, false}, {false, false}, {true, true}, {false, true}};
    RECT area{};
    GetClientRect(app.canvas, &area);
    for (const auto attempt : order) {
        const HWND surface = CreateWindowExW(0, SurfaceClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0,
                                             std::max(1L, area.right), std::max(1L, area.bottom), app.canvas,
                                             nullptr, GetModuleHandleW(nullptr), &app);
        if (!surface) return;
        auto renderer = attempt.d3d ? render::CreateD3D11(surface, attempt.software)
                                    : render::CreateOpenGL(surface, attempt.software);
        if (renderer) {
            app.surface = surface;
            app.renderer = std::move(renderer);
            return;
        }
        DestroyWindow(surface);
    }
}

void ShowConfirm(App& app, bool show) {
    app.confirmPending = show;
    for (const HWND button : {app.confirm, app.cancelLoad}) {
        if (!button) continue;
        if (show) SetWindowPos(button, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        else ShowWindow(button, SW_HIDE);
    }
}

// Explains why a file needs confirmation, with a memory estimate when the size is known.
std::wstring OversizeMessage(uint64_t faces, uint64_t bytes) {
    const auto grouped = [](uint64_t value) {
        std::wstring text = std::to_wstring(value);
        for (int i = int(text.size()) - 3; i > 0; i -= 3) text.insert(size_t(i), 1, L',');
        return text;
    };
    const auto gigabytes = [](uint64_t value) {
        wchar_t text[32]{};
        swprintf_s(text, L"%.1f", value / 1073741824.0);
        return std::wstring(text);
    };
    std::wstring text;
    if (faces) text = lang::Text(IDS_OVERSIZE_FACES, {grouped(faces)});
    else if (bytes > stl::MaxBytes) text = lang::Text(IDS_OVERSIZE_BYTES, {grouped(bytes >> 20)});
    else text = lang::Text(IDS_OVERSIZE);
    // Roughly 200 bytes per face: triangles, GPU vertices and the driver's copy.
    const uint64_t estimate = faces ? faces * 200 : bytes ? bytes * 4 : 0;
    if (estimate) {
        text += lang::Text(IDS_OVERSIZE_ESTIMATE, {gigabytes(estimate)});
        MEMORYSTATUSEX memory{sizeof(memory)};
        if (GlobalMemoryStatusEx(&memory) && estimate > memory.ullAvailPhys)
            text += lang::Text(IDS_OVERSIZE_AVAILABLE, {gigabytes(memory.ullAvailPhys)});
        text += lang::Text(IDS_OVERSIZE_END);
    }
    return text + lang::Text(IDS_OVERSIZE_QUESTION);
}

void OpenModel(App& app, std::wstring path, bool extended = false, bool recolor = false) {
    if (app.loading) {
        app.queued = std::move(path);
        return;
    }
    ShowConfirm(app, false);
    app.extendedLoad = extended;
    try {
        auto result = std::make_shared<LoadResult>();
        result->recolor = recolor;
        const int colorFormat = ColorFormat(path);
        result->colorsRequested = recolor || (colorFormat >= 0 && app.autoColors[colorFormat]) ||
                                  (app.keepView && app.colorsRequested);
        app.colorError = false;
        if (!recolor) {
            app.filename = std::filesystem::path(path).filename().wstring();
            app.path = path;
            SetWindowTextW(app.window, (app.filename + L" - " + AppTitle).c_str());
            app.mesh = {};
            app.faces = 0;
            app.partList.clear();
            app.selectedPart = -1;
            app.hasColor = app.colorsLoaded = app.colorsRequested = app.sliced = false;
            app.gpuModel = false;
            ShowWindow(app.parts, SW_HIDE);
            if (app.renderer) app.renderer->Upload({});
            ShowSurface(app);
        }
        std::thread(ReadModel, std::move(path), result, app.window, extended, app.palette.model).detach();
        app.loading = std::move(result);
        if (!recolor) app.message = lang::Text(IDS_LOADING);
    } catch (const std::exception&) {
        if (recolor) app.colorError = true;
        else app.message = lang::Text(IDS_LOAD_START_FAILED);
    }
    if (recolor) LayoutParts(app);
    else EnableWindow(app.reset, FALSE);
    Refresh(app);
}

void FinishLoad(App& app) {
    if (!app.loading || !app.loading->ready.load(std::memory_order_acquire)) return;
    auto result = std::move(app.loading);
    if (!app.queued.empty()) {
        auto path = std::move(app.queued);
        app.queued.clear();
        app.keepView = false;
        OpenModel(app, std::move(path));
        return;
    }
    if (result->recolor && (result->tooLarge || !result->error.empty())) {
        app.colorError = true;
        LayoutParts(app);
        return;
    }
    if (result->tooLarge) {
        app.oversizeFaces = result->faces;
        app.oversizeBytes = result->bytes;
        app.message = OversizeMessage(result->faces, result->bytes);
        ShowConfirm(app, true);
        EnableWindow(app.reset, FALSE);
        Refresh(app);
        return;
    }
    auto& loaded = result->model;
    app.mesh = std::move(loaded.mesh);
    app.faces = app.mesh.triangles.size();
    app.partList = std::move(loaded.parts);
    app.hasColor = loaded.hasColor;
    app.colorsLoaded = !app.mesh.colors.empty();
    app.colorsRequested = result->colorsRequested;
    app.sliced = loaded.sliced;
    app.format = loaded.format;
    app.fileUnit = loaded.unit;
    if (!result->recolor || app.selectedPart >= int(app.partList.size())) app.selectedPart = -1;
    if (!result->recolor) app.partsScroll = 0;
    app.gpuModel = app.faces > 0 && app.renderer && app.renderer->Upload(std::move(result->vertices));
    // The CPU renderer is the only other reader of the triangles.
    if (app.gpuModel) {
        std::vector<stl::Triangle>{}.swap(app.mesh.triangles);
        std::vector<std::array<uint32_t, 3>>{}.swap(app.mesh.colors);
    }
    app.message = std::move(result->error);
    if (!app.keepView && !result->recolor) app.view = {};
    app.keepView = false;
    EnableWindow(app.reset, app.faces > 0);
    ShowSurface(app);
    LayoutParts(app);
    UpdateSettings(app);
    Refresh(app);
}

// Rebuilds the renderer (after a settings change or a lost device) and reloads the model.
void RestartRenderer(App& app) {
    CreateRenderer(app);
    if (!app.path.empty() && !app.loading && !app.confirmPending) {
        app.keepView = true;
        OpenModel(app, app.path, app.extendedLoad);
    }
    Refresh(app);
}

void Browse(App& app) {
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = app.window;
    const auto filter = model::DialogFilter();
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (GetOpenFileNameW(&dialog)) {
        path.resize(wcslen(path.c_str()));
        OpenModel(app, std::move(path));
    }
}

void DrawTextLine(HDC dc, std::wstring_view text, RECT box, HFONT font, COLORREF color, UINT flags) {
    const auto previous = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &box, DT_NOPREFIX | flags);
    SelectObject(dc, previous);
}

int TextWidth(HWND window, HFONT font, std::wstring_view text) {
    const HDC dc = GetDC(window);
    const auto previous = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.data(), int(text.size()), &size);
    SelectObject(dc, previous);
    ReleaseDC(window, dc);
    return size.cx;
}

// The unit the on-screen numbers are in: a unit stated in the file (3MF) wins over the setting.
enum class UnitKind { Metric, Inch, Foot };

const wchar_t* UnitSuffix(const App& app) {
    return !app.fileUnit.empty() ? app.fileUnit.c_str() : Units[app.unit].suffix;
}

UnitKind EffectiveUnit(const App& app) {
    const std::wstring_view suffix = UnitSuffix(app);
    if (suffix == L" in") return UnitKind::Inch;
    if (suffix == L" ft") return UnitKind::Foot;
    return UnitKind::Metric;
}

// Grid spacing that reads naturally in the unit, and how often a line is emphasised:
// metric 1-2-5 steps with heavier lines every 5 or 10 units; inches in binary fractions with
// heavier lines on whole inches (or every foot); feet in inch fractions up to round feet.
struct GridSpacing {
    double step;
    int major;
};

GridSpacing MetricGrid(double raw) {
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    if (raw <= magnitude) return {magnitude, 5};
    if (raw <= 2 * magnitude) return {2 * magnitude, 5};
    if (raw <= 5 * magnitude) return {5 * magnitude, 2};
    return {10 * magnitude, 5};
}

GridSpacing NiceGrid(double raw, UnitKind kind) {
    if (!(raw > 0)) return {1, 5};
    if (kind == UnitKind::Inch) {
        static constexpr double steps[] = {1.0 / 64, 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2,
                                           1, 2, 3, 6, 12, 24, 36, 60, 120, 240, 600, 1200};
        for (const double step : steps) {
            if (step < raw) continue;
            const int major = step < 1 ? int(std::lround(1 / step)) : step < 12 ? int(std::lround(12 / step)) : 5;
            return {step, std::max(2, major)};
        }
        return {MetricGrid(raw / 12).step * 12, 5};
    }
    if (kind == UnitKind::Foot) {
        static constexpr double steps[] = {1.0 / 12, 1.0 / 6, 1.0 / 4, 1.0 / 2, 1, 2, 5, 10, 20, 50, 100};
        for (const double step : steps)
            if (step >= raw) return {step, step < 1 ? std::max(2, int(std::lround(1 / step))) : 5};
    }
    return MetricGrid(raw);
}

// Inches below one read better as fractions ("1/4"); everything else uses plain decimals.
std::wstring FormatLength(double value, UnitKind kind) {
    if (kind == UnitKind::Inch && value < 1) {
        for (int denominator = 2; denominator <= 64; denominator *= 2) {
            const double numerator = value * denominator;
            if (std::abs(numerator - std::round(numerator)) < 1e-9)
                return std::to_wstring(std::lround(numerator)) + L"/" + std::to_wstring(denominator);
        }
    }
    wchar_t text[32]{};
    swprintf_s(text, L"%.5g", value);
    return text;
}

// What is on screen: the whole model, or the selected part shown on its own (centred and
// rescaled as if it had been opened by itself).
struct ShownFrame {
    double center[3], size[3], diameter;   // file units
    stl::Point offset;                     // placement in normalised model space
    float scale;
};

ShownFrame Shown(const App& app) {
    const auto& m = app.mesh;
    ShownFrame f{{m.center[0], m.center[1], m.center[2]}, {m.width, m.depth, m.height}, m.diameter, {}, 1};
    if (app.selectedPart < 0 || size_t(app.selectedPart) >= app.partList.size()) return f;
    const auto& part = app.partList[size_t(app.selectedPart)];
    const double mid[3] = {(part.min.x + part.max.x) * 0.5, (part.min.y + part.max.y) * 0.5,
                           (part.min.z + part.max.z) * 0.5};
    const double dx = part.max.x - part.min.x, dy = part.max.y - part.min.y, dz = part.max.z - part.min.z;
    const double length = std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1e-9);
    for (int i = 0; i < 3; ++i) {
        f.center[i] = m.center[i] + mid[i] * m.diameter;
        f.size[i] = part.size[i];
    }
    f.diameter = length * m.diameter;
    f.offset = {float(mid[0]), float(mid[1]), float(mid[2])};
    f.scale = float(1 / length);
    return f;
}

GridSpacing GridFor(const App& app) {
    if (!app.showGrid || app.faces == 0) return {0, 5};
    const auto f = Shown(app);
    return NiceGrid(std::max({f.size[0], f.size[1], f.diameter * 0.2}) * 1.6 / 12, EffectiveUnit(app));
}

// Everything the GPU back ends need for one frame.
render::Scene BuildScene(const App& app, int width, int height) {
    render::Scene scene;
    scene.view = app.view;
    scene.perspective = app.perspective;
    scene.width = width;
    scene.height = height;
    scene.background = app.palette.background;
    scene.model = app.palette.model;
    scene.modelColors = app.colorsLoaded;
    if (app.selectedPart >= 0 && size_t(app.selectedPart) < app.partList.size()) {
        const auto& part = app.partList[size_t(app.selectedPart)];
        scene.first = uint32_t(part.first * 3);
        scene.count = uint32_t(part.count * 3);
    }
    const auto& m = app.mesh;
    const auto shown = Shown(app);
    scene.offset = shown.offset;
    scene.scale = shown.scale;
    // Floor grid under what is shown, aligned to the file's coordinate system.
    if (const auto grid = GridFor(app); grid.step > 0) {
        const double step = grid.step;
        const double half = std::max({shown.size[0], shown.size[1], shown.diameter * 0.2}) * 0.8;
        const long long x0 = std::llround(std::floor((shown.center[0] - half) / step));
        const long long x1 = std::llround(std::ceil((shown.center[0] + half) / step));
        const long long y0 = std::llround(std::floor((shown.center[1] - half) / step));
        const long long y1 = std::llround(std::ceil((shown.center[1] + half) / step));
        const double floorZ = shown.center[2] - shown.size[2] / 2 - shown.diameter * 0.002;
        const auto bg = app.palette.background;
        const bool dark = 299 * GetRValue(bg) + 587 * GetGValue(bg) + 114 * GetBValue(bg) < 128000;
        const float tone = dark ? 1.f : 0.f;
        const auto line = [&](double ax, double ay, double bx, double by, long long index) {
            const float alpha = index % grid.major == 0 ? 0.20f : 0.08f;
            const auto a = m.ToModel(ax, ay, floorZ), b = m.ToModel(bx, by, floorZ);
            scene.grid.push_back({a.x, a.y, a.z, tone, tone, tone, alpha});
            scene.grid.push_back({b.x, b.y, b.z, tone, tone, tone, alpha});
        };
        for (long long i = x0; i <= x1; ++i) line(i * step, y0 * step, i * step, y1 * step, i);
        for (long long i = y0; i <= y1; ++i) line(x0 * step, i * step, x1 * step, i * step, i);
    }
    // Axes at the file origin, or at the shown box's corner when the origin is far away.
    scene.axes = app.showAxes;
    scene.axisLength = 0.42f / shown.scale;
    scene.origin = m.ToModel(0, 0, 0);
    const stl::Point o{(scene.origin.x - shown.offset.x) * shown.scale, (scene.origin.y - shown.offset.y) * shown.scale,
                       (scene.origin.z - shown.offset.z) * shown.scale};
    if (std::sqrt(o.x * o.x + o.y * o.y + o.z * o.z) > 0.9f)
        scene.origin = m.ToModel(shown.center[0] - shown.size[0] / 2, shown.center[1] - shown.size[1] / 2,
                                 shown.center[2] - shown.size[2] / 2);
    return scene;
}

void DrawScene(App& app) {
    if (!app.renderer || !app.gpuModel) return;
    RECT area{};
    GetClientRect(app.surface, &area);
    if (!app.renderer->Draw(BuildScene(app, area.right, area.bottom)))
        PostMessageW(app.window, RendererLost, 0, 0);
}

// The canvas shows the empty / loading / error state, or the CPU-rendered model when no GPU
// renderer could be created.
void PaintCanvas(App& app, HDC dc, RECT bounds) {
    const int width = bounds.right, height = bounds.bottom;
    if (width <= 0 || height <= 0) return;
    if (!app.gpuModel && !app.mesh.triangles.empty()) {
        const double shrink = std::min(1.0, 900.0 / std::max(width, height));
        size_t first = 0, count = SIZE_MAX;
        if (app.selectedPart >= 0 && size_t(app.selectedPart) < app.partList.size()) {
            first = app.partList[size_t(app.selectedPart)].first;
            count = app.partList[size_t(app.selectedPart)].count;
        }
        const int frameWidth = std::max(1, int(width * shrink)), frameHeight = std::max(1, int(height * shrink));
        const auto shown = Shown(app);
        const auto frame = stl::Render(app.mesh, frameWidth, frameHeight, app.view, 100'000, 30'000'000,
                                      app.palette, false, first, count,
                                      {app.perspective, shown.offset, shown.scale});
        stl::PaintFrame(dc, bounds, frame);
        return;
    }
    SetDCBrushColor(dc, app.palette.background);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (app.gpuModel) return;
    const auto center = height / 2;
    const bool idle = app.message.empty();
    const auto bg = app.palette.background;
    const bool dark = 299 * GetRValue(bg) + 587 * GetGValue(bg) + 114 * GetBValue(bg) < 128000;
    if (idle) {
        // Nothing open: a dashed build plate with a faint grid is the place to drop a file.
        const int plateW = std::min(width - app.Px(64), app.Px(520)), plateH = std::min(height - app.Px(48), app.Px(250));
        if (plateW > app.Px(160) && plateH > app.Px(110)) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            const float x = float(width - plateW) / 2, y = float(height - plateH) / 2, r = float(app.Px(12));
            Gdiplus::GraphicsPath plate;
            plate.AddArc(x, y, 2 * r, 2 * r, 180, 90);
            plate.AddArc(x + plateW - 2 * r, y, 2 * r, 2 * r, 270, 90);
            plate.AddArc(x + plateW - 2 * r, y + plateH - 2 * r, 2 * r, 2 * r, 0, 90);
            plate.AddArc(x, y + plateH - 2 * r, 2 * r, 2 * r, 90, 90);
            plate.CloseFigure();
            const BYTE tone = dark ? 255 : 0;
            Gdiplus::SolidBrush wash(Gdiplus::Color(dark ? 10 : 12, tone, tone, tone));
            g.FillPath(&wash, &plate);
            g.SetClip(&plate);
            Gdiplus::Pen grid(Gdiplus::Color(dark ? 16 : 20, tone, tone, tone), 1);
            const float step = float(app.Px(26));
            for (float gx = x + std::fmod(float(plateW) / 2, step); gx < x + plateW; gx += step) g.DrawLine(&grid, gx, y, gx, y + plateH);
            for (float gy = y + std::fmod(float(plateH) / 2, step); gy < y + plateH; gy += step) g.DrawLine(&grid, x, gy, x + plateW, gy);
            g.ResetClip();
            Gdiplus::Pen edge(Gdiplus::Color(dark ? 110 : 120, tone, tone, tone), float(app.Px(2)) * 0.75f);
            const Gdiplus::REAL dashes[] = {4, 3};
            edge.SetDashPattern(dashes, 2);
            g.DrawPath(&edge, &plate);
        }
    }
    RECT heading{app.Px(24), center - app.Px(54), width - app.Px(24), center + app.Px(6)};
    RECT detail{app.Px(24), center + app.Px(15), width - app.Px(24), center + app.Px(app.confirmPending ? 85 : 65)};
    DrawTextLine(dc, idle ? lang::Text(IDS_DROP_HINT) : app.filename, heading,
                 app.titleFont, dark ? PaperOnDark : InkOnLight, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawTextLine(dc, idle ? lang::Text(IDS_DROP_DETAIL) : app.message, detail,
                 app.bodyFont, dark ? PencilOnDark : PencilOnLight, DT_CENTER | DT_WORDBREAK);
}

LRESULT CALLBACK SurfaceProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;   // mouse input goes to the canvas underneath
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
        if (!app || app->surface != window || !app->renderer) return 0;
        // Wait for the GPU first, then apply the mouse moves that arrived meanwhile, so the frame
        // shows where the pointer is now rather than where it was a frame ago.
        app->renderer->WaitForFrame();
        MSG pending{};
        while (PeekMessageW(&pending, app->canvas, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE)) DispatchMessageW(&pending);
        ValidateRect(window, nullptr);   // this frame already includes those moves
        DrawScene(*app);
        return 0;
    }
    }
    return DefWindowProcW(window, msg, wp, lp);
}

void RefreshView(App& app) {
    RedrawModel(app);
    InvalidateRect(app.cube, nullptr, FALSE);
}

// Smoothly moves the camera to `target`, taking the short way round on both angles.
void AnimateTo(App& app, stl::View target) {
    app.animFrom = app.view;
    target.yaw = app.view.yaw + std::remainder(target.yaw - app.view.yaw, FullTurn);
    target.pitch = app.view.pitch + std::remainder(target.pitch - app.view.pitch, FullTurn);
    app.animTo = target;
    app.animStart = GetTickCount64();
    app.animating = true;
    SetTimer(app.window, AnimTimer, 10, nullptr);
}

void StepAnimation(App& app) {
    if (!app.animating) {
        KillTimer(app.window, AnimTimer);
        return;
    }
    const double t = std::min(1.0, (GetTickCount64() - app.animStart) / 280.0);
    const double e = 1 - std::pow(1 - t, 3);   // ease-out cubic
    const auto mix = [e](double a, double b) { return a + (b - a) * e; };
    const auto& a = app.animFrom;
    const auto& b = app.animTo;
    app.view = {mix(a.yaw, b.yaw), mix(a.pitch, b.pitch), std::exp(mix(std::log(a.zoom), std::log(b.zoom))),
                mix(a.panX, b.panX), mix(a.panY, b.panY)};
    if (t >= 1) {
        app.view.yaw = std::remainder(b.yaw, FullTurn);
        app.view.pitch = std::remainder(b.pitch, FullTurn);
        app.animating = false;
        KillTimer(app.window, AnimTimer);
    }
    RefreshView(app);
}

void StopAnimation(App& app) {
    app.animating = false;
    KillTimer(app.window, AnimTimer);
}

void Reset(App& app) { AnimateTo(app, {}); }

void ToggleAxes(App& app) {
    app.showAxes = !app.showAxes;
    WriteSetting(L"ShowAxes", app.showAxes);
    RefreshView(app);
}

void TogglePerspective(App& app) {
    app.perspective = !app.perspective;
    WriteSetting(L"Perspective", app.perspective);
    RefreshView(app);
}

void ToggleGrid(App& app) {
    app.showGrid = !app.showGrid;
    WriteSetting(L"ShowGrid", app.showGrid);
    Refresh(app);
}

// ---- Settings window ---------------------------------------------------------------------------
// One page, grouped: display, colours, automatic colour loading, then language and renderer.
// Changes apply at once; the main window waits (disabled) until the window closes.
enum : int {
    SetPerspective = 200, SetAxes, SetGrid, SetUnits, SetUnitNote, SetBackground, SetModel, SetResetColors,
    SetLanguage, SetRenderer, SetRendererNote, SetAutoColors /* + ColorFormats index */,
    SetTheme = 230, SetPreviewColors
};
constexpr wchar_t SettingsClass[] = L"StlQuickView.Settings";
HFONT settingsFont{};
POINT settingsPosition{LONG_MIN, LONG_MIN};   // kept while the window is rebuilt

// Applies and saves a colour: 1 background, 2 model, 3 restore both defaults.
// Picking a background switches to the custom theme. Restoring the defaults resets the model
// colour and the custom background, and keeps the theme.
void ChangeColor(App& app, HWND owner, int which) {
    const COLORREF oldModel = app.palette.model;
    if (which == 3) {
        app.palette.model = stl::Palette{}.model;
        app.customBackground = stl::Palette{}.background;
    } else {
        static COLORREF custom[16]{};
        auto& color = which == 1 ? app.customBackground : app.palette.model;
        CHOOSECOLORW picker{sizeof(picker)};
        picker.hwndOwner = owner;
        picker.rgbResult = color;
        picker.lpCustColors = custom;
        picker.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (!ChooseColorW(&picker)) return;
        color = picker.rgbResult;
        if (which == 1) {
            app.themeMode = stl::ThemeCustom;
            WriteSetting(L"Theme", app.themeMode);
            if (app.settingsWindow) SendDlgItemMessageW(app.settingsWindow, SetTheme, CB_SETCURSEL, app.themeMode, 0);
        }
    }
    const auto background = RegSetKeyValueW(HKEY_CURRENT_USER, stl::SettingsKey, L"Background", REG_DWORD,
                                            &app.customBackground, sizeof(COLORREF));
    const auto model = RegSetKeyValueW(HKEY_CURRENT_USER, stl::SettingsKey, L"Model", REG_DWORD,
                                       &app.palette.model, sizeof(COLORREF));
    if (background != ERROR_SUCCESS || model != ERROR_SUCCESS)
        MessageBoxW(owner, lang::Text(IDS_COLOR_NOT_SAVED).c_str(), L"STL Quick View", MB_OK | MB_ICONINFORMATION);
    if (app.palette.model != oldModel && app.colorsLoaded && !app.loading &&
        app.gpuModel && app.renderer->Api() == L"OpenGL")
        OpenModel(app, app.path, app.extendedLoad, true);
    ApplyTheme(app);
}

// Texts that follow the open file and the running renderer.
void UpdateSettings(App& app) {
    if (!app.settingsWindow) return;
    std::wstring unit;
    if (!app.fileUnit.empty()) unit = lang::Text(IDS_FILE_UNIT, {app.fileUnit.substr(1)});
    else if (app.faces > 0) unit = lang::Text(IDS_FILE_NO_UNIT);
    SetDlgItemTextW(app.settingsWindow, SetUnitNote, unit.c_str());
    std::wstring current = lang::Text(IDS_CURRENT_CPU);
    if (app.renderer) {
        current = lang::Text(IDS_CURRENT, {app.renderer->Api()});
        if (const auto adapter = app.renderer->Adapter(); !adapter.empty()) current += L" · " + adapter;
    }
    SetDlgItemTextW(app.settingsWindow, SetRendererNote, current.c_str());
    for (const int swatch : {SetBackground, SetModel}) InvalidateRect(GetDlgItem(app.settingsWindow, swatch), nullptr, TRUE);
}

// Creates the controls; returns the client height (96-DPI units) they need.
int BuildSettings(App& app, HWND window) {
    constexpr int Width = 480, Margin = 12, Inner = 24, Row = 26, Label = 110;
    auto add = [&](const wchar_t* type, const std::wstring& text, DWORD style, int x, int y, int w, int h, int id) {
        const HWND control = CreateWindowExW(0, type, text.c_str(), WS_CHILD | WS_VISIBLE | style,
                                             app.Px(x), app.Px(y), app.Px(w), app.Px(h), window,
                                             reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(settingsFont), FALSE);
        return control;
    };
    auto group = [&](unsigned title, int y, int rows, int extra = 0) {
        add(L"BUTTON", lang::Text(title), BS_GROUPBOX, Margin, y, Width - 2 * Margin, 24 + rows * Row + extra, -1);
        return y + 22;
    };
    auto check = [&](unsigned text, bool on, int x, int y, int w, int id, bool first = false) {
        const HWND box = add(L"BUTTON", lang::Text(text), BS_AUTOCHECKBOX | WS_TABSTOP | (first ? WS_GROUP : 0),
                             x, y, w, 22, id);
        SendMessageW(box, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    };
    auto combo = [&](int x, int y, int w, int id, const std::vector<std::wstring>& items, UINT selected) {
        const HWND box = add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, x, y, w, 200, id);
        for (const auto& item : items) SendMessageW(box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
        SendMessageW(box, CB_SETCURSEL, selected, 0);
    };
    auto label = [&](const std::wstring& text, int x, int y, int w, int id = -1) {
        return add(L"STATIC", text, SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, x, y + 3, w, 20, id);
    };
    const int column = Inner + Label, fieldWidth = Width - Margin - 12 - column;

    // Display: the three view switches (with their keys), then the unit for the grid.
    int y = group(IDS_GROUP_DISPLAY, 8, 3, 30);
    check(IDS_MENU_PERSPECTIVE, app.perspective, Inner, y, 200, SetPerspective, true);
    check(IDS_MENU_AXES, app.showAxes, Inner + 210, y, 200, SetAxes);
    y += Row;
    check(IDS_MENU_GRID, app.showGrid, Inner, y, 200, SetGrid);
    y += Row + 4;
    label(lang::Text(IDS_MENU_UNITS), Inner, y, Label - 8);
    std::vector<std::wstring> units;
    for (const auto& unit : Units) units.push_back(lang::Text(unit.menu));
    combo(column, y, 170, SetUnits, units, app.unit);
    y += Row + 2;
    label(L"", Inner, y - 2, Width - Margin - 12 - Inner, SetUnitNote);
    y += Row + 10;

    // Appearance: the theme, then the custom background and the model colour (which no theme changes).
    y = group(IDS_GROUP_COLORS, y, 2, 8);
    label(lang::Text(IDS_THEME), Inner, y, Label - 8);
    combo(column, y, 200, SetTheme, {lang::Text(IDS_THEME_AUTO), lang::Text(IDS_THEME_DARK), lang::Text(IDS_THEME_LIGHT),
                                     lang::Text(IDS_THEME_CUSTOM)}, app.themeMode);
    y += Row + 6;
    label(lang::Text(IDS_MENU_BACKGROUND), Inner, y + 2, Label - 8);
    add(L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP | WS_GROUP, column, y + 1, 44, 24, SetBackground);
    label(lang::Text(IDS_MENU_MODEL_COLOR), column + 62, y + 2, 60);
    add(L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, column + 124, y + 1, 44, 24, SetModel);
    add(L"BUTTON", lang::Text(IDS_MENU_RESET_COLORS), BS_PUSHBUTTON | WS_TABSTOP, Width - Margin - 12 - 140, y, 140, 26,
        SetResetColors);
    y += Row + 20;

    // Automatic colour loading, one box per format, then colours in the Explorer preview pane.
    y = group(IDS_MENU_AUTO_COLORS, y, 2);
    for (int i = 0; i < int(std::size(ColorFormats)); ++i) {
        const HWND box = add(L"BUTTON", ColorFormats[i], BS_AUTOCHECKBOX | WS_TABSTOP | (i == 0 ? WS_GROUP : 0),
                             Inner + i * 100, y, 90, 22, SetAutoColors + i);
        SendMessageW(box, BM_SETCHECK, app.autoColors[i] ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    y += Row;
    check(IDS_SHOW_PREVIEW_COLORS, stl::ReadPreviewColors(), Inner, y, Width - 2 * Inner, SetPreviewColors, true);
    y += Row + 12;

    // General: language (names in their own language) and renderer.
    y = group(IDS_GROUP_GENERAL, y, 3, 10);
    label(lang::Text(IDS_MENU_LANGUAGE), Inner, y, Label - 8);
    combo(column, y, fieldWidth, SetLanguage, {lang::Text(IDS_LANGUAGE_AUTO), L"English", L"繁體中文"}, lang::Chosen());
    y += Row + 4;
    label(lang::Text(IDS_MENU_RENDERER), Inner, y, Label - 8);
    std::vector<std::wstring> engines;
    for (const auto& option : RendererOptions) engines.push_back(option.menu ? option.menu : lang::Text(IDS_RENDERER_AUTO));
    combo(column, y, fieldWidth, SetRenderer, engines, app.rendererChoice);
    y += Row + 2;
    label(L"", column, y - 2, fieldWidth, SetRendererNote);
    y += Row + 22;

    // Footer: version and Close.
    label(lang::Text(IDS_MENU_VERSION, {STLQV_VERSION_LABEL_WSTR}), Margin + 2, y + 2, 260, -1);
    add(L"BUTTON", lang::Text(IDS_CLOSE), BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, Width - Margin - 96, y, 96, 28, IDOK);
    return y + 28 + Margin;
}

LRESULT CALLBACK SettingsProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_CTLCOLORSTATIC: {
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(id == SetUnitNote || id == SetRendererNote ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        const COLORREF color = item.CtlID == SetBackground ? app->customBackground : app->palette.model;
        RECT box = item.rcItem;
        FillRect(item.hDC, &box, GetSysColorBrush(COLOR_WINDOW));
        const HBRUSH frame = CreateSolidBrush(GetSysColor((item.itemState & ODS_FOCUS) ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
        FrameRect(item.hDC, &box, frame);
        if (item.itemState & ODS_FOCUS) { InflateRect(&box, -1, -1); FrameRect(item.hDC, &box, frame); }
        DeleteObject(frame);
        InflateRect(&box, -3, -3);
        const HBRUSH fill = CreateSolidBrush(color);
        FillRect(item.hDC, &box, fill);
        DeleteObject(fill);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const auto checked = [&] { return IsDlgButtonChecked(window, id) == BST_CHECKED; };
        const auto selected = [&] { return UINT(SendDlgItemMessageW(window, id, CB_GETCURSEL, 0, 0)); };
        if (id == IDOK || id == IDCANCEL) { SendMessageW(window, WM_CLOSE, 0, 0); return 0; }
        if (HIWORD(wp) == BN_CLICKED) {
            if (id == SetPerspective && checked() != app->perspective) TogglePerspective(*app);
            if (id == SetAxes && checked() != app->showAxes) ToggleAxes(*app);
            if (id == SetGrid && checked() != app->showGrid) ToggleGrid(*app);
            if (id == SetBackground || id == SetModel || id == SetResetColors)
                ChangeColor(*app, window, id == SetBackground ? 1 : id == SetModel ? 2 : 3);
            if (id == SetPreviewColors) WriteSetting(stl::PreviewColorsSetting, checked());   // read by the next preview
            if (id >= SetAutoColors && id < SetAutoColors + int(std::size(ColorFormats))) {
                const int format = id - SetAutoColors;
                app->autoColors[format] = checked();
                WriteSetting(AutoColorSettings[format], app->autoColors[format]);
                // Turning it on loads the colours of an open file of that format.
                if (app->autoColors[format] && ColorFormat(app->path) == format && !app->loading && app->faces &&
                    app->hasColor && !app->colorsRequested)
                    OpenModel(*app, app->path, app->extendedLoad, true);
            }
            UpdateSettings(*app);
        }
        if (HIWORD(wp) == CBN_SELCHANGE) {
            if (id == SetUnits && selected() < std::size(Units)) {
                app->unit = selected();
                WriteSetting(L"Unit", app->unit);
                Refresh(*app);
            }
            if (id == SetRenderer && selected() < std::size(RendererOptions) && selected() != app->rendererChoice) {
                app->rendererChoice = selected();
                WriteSetting(L"Renderer", app->rendererChoice);
                RestartRenderer(*app);
                UpdateSettings(*app);
            }
            if (id == SetTheme && selected() <= stl::ThemeCustom && selected() != app->themeMode) {
                app->themeMode = selected();
                WriteSetting(L"Theme", app->themeMode);
                ApplyTheme(*app);
            }
            if (id == SetLanguage && selected() <= lang::TraditionalChinese && lang::Choice(selected()) != lang::Chosen()) {
                lang::Choose(lang::Choice(selected()));
                Retranslate(*app);
                app->settingsRebuild = true;   // the window comes back in the new language
                PostMessageW(window, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    }
    case WM_CLOSE: {
        RECT rect{};
        GetWindowRect(window, &rect);
        settingsPosition = {rect.left, rect.top};
        // Re-enable the owner first, so Windows hands activation back to it.
        if (!app->settingsRebuild) EnableWindow(app->window, TRUE);
        DestroyWindow(window);
        return 0;
    }
    case WM_DESTROY:
        app->settingsWindow = nullptr;
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

// Shows the settings window and returns when it closes (rebuilding it after a language change).
void Settings(App& app) {
    static const bool registered = [] {
        const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSW type{0, SettingsProc, 0, 0, GetModuleHandleW(nullptr), nullptr, LoadCursorW(nullptr, IDC_ARROW),
                       GetSysColorBrush(COLOR_WINDOW), nullptr, SettingsClass};
        return RegisterClassW(&type) != 0;
    }();
    if (!registered || app.settingsWindow) return;
    settingsPosition = {LONG_MIN, LONG_MIN};
    EnableWindow(app.window, FALSE);
    bool quit = false;
    int focus = SetPerspective;
    do {
        app.settingsRebuild = false;
        settingsFont = CreateFontW(-app.Px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                   CLEARTYPE_QUALITY, 0, lang::Text(IDS_FONT).c_str());
        constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
        constexpr DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
        const HWND window = CreateWindowExW(exStyle, SettingsClass, lang::Text(IDS_SETTINGS_TITLE).c_str(), style,
                                            0, 0, 0, 0, app.window, nullptr, GetModuleHandleW(nullptr), &app);
        if (!window) break;
        app.settingsWindow = window;
        RECT size{0, 0, app.Px(480), app.Px(BuildSettings(app, window))};
        AdjustWindowRectExForDpi(&size, style, FALSE, exStyle, app.dpi);
        const int w = size.right - size.left, h = size.bottom - size.top;
        POINT at = settingsPosition;
        if (at.x == LONG_MIN) {   // first time: centred on the viewer
            RECT owner{};
            GetWindowRect(app.window, &owner);
            at = {(owner.left + owner.right - w) / 2, (owner.top + owner.bottom - h) / 2};
        }
        SetWindowPos(window, nullptr, at.x, at.y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        UpdateSettings(app);
        ShowWindow(window, SW_SHOW);
        SetFocus(GetDlgItem(window, focus));
        MSG message{};
        while (app.settingsWindow) {
            if (GetMessageW(&message, nullptr, 0, 0) <= 0) {
                quit = true;
                break;
            }
            if (IsDialogMessageW(window, &message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        DeleteObject(settingsFont);
        settingsFont = nullptr;
        if (quit) {
            PostQuitMessage(int(message.wParam));
            break;
        }
        focus = SetLanguage;
    } while (app.settingsRebuild);
    EnableWindow(app.window, TRUE);
    SetActiveWindow(app.window);
}

struct CubeFace {
    unsigned label;   // string ID
    int axis, sign;
    double yaw, pitch;
    double right[3], up[3];   // label orientation on the face, in model axes
};
constexpr CubeFace Faces[] = {
    {IDS_FACE_FRONT, 1, -1, 0, 0, {1, 0, 0}, {0, 0, 1}},
    {IDS_FACE_BACK, 1, 1, HalfTurn, 0, {-1, 0, 0}, {0, 0, 1}},
    {IDS_FACE_RIGHT, 0, 1, -QuarterTurn, 0, {0, 1, 0}, {0, 0, 1}},
    {IDS_FACE_LEFT, 0, -1, QuarterTurn, 0, {0, -1, 0}, {0, 0, 1}},
    {IDS_FACE_TOP, 2, 1, 0, QuarterTurn, {1, 0, 0}, {0, 1, 0}},
    {IDS_FACE_BOTTOM, 2, -1, 0, -QuarterTurn, {1, 0, 0}, {0, -1, 0}}
};

void PickFace(App& app, const CubeFace& face) {
    AnimateTo(app, {face.yaw, face.pitch, app.view.zoom, 0, 0});
}

// Orthographic projection of the view cube into its window.
struct CubeProjection {
    double cy, sy, cp, sp, center, radius;
    CubeProjection(const stl::View& view, const RECT& area)
        : cy(std::cos(view.yaw)), sy(std::sin(view.yaw)), cp(std::cos(view.pitch)), sp(std::sin(view.pitch)),
          center(area.right * 0.5), radius(area.right * 0.25) {}
    // Screen-space image of a direction (no translation).
    Gdiplus::PointF Vector(const double v[3]) const {
        const double away = sy * v[0] + cy * v[1];
        return {float(radius * (cy * v[0] - sy * v[1])), float(-radius * (sp * away + cp * v[2]))};
    }
    Gdiplus::PointF Point(const double v[3]) const {
        const auto p = Vector(v);
        return {float(center) + p.X, float(center) + p.Y};
    }
    double Facing(const CubeFace& face) const {
        const double toward[] = {-cp * sy, -cp * cy, sp};
        return toward[face.axis] * face.sign;
    }
    void Corners(const CubeFace& face, Gdiplus::PointF out[4]) const {
        constexpr int corners[][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (int i = 0; i < 4; ++i) {
            double coord[3]{};
            coord[face.axis] = face.sign;
            coord[(face.axis + 1) % 3] = corners[i][0];
            coord[(face.axis + 2) % 3] = corners[i][1];
            out[i] = Point(coord);
        }
    }
};

int CubeFaceAt(const App& app, HWND window, POINT point) {
    RECT area{};
    GetClientRect(window, &area);
    const CubeProjection projection(app.view, area);
    for (int i = 0; i < int(ARRAYSIZE(Faces)); ++i) {
        if (projection.Facing(Faces[i]) <= 0.001) continue;
        Gdiplus::PointF corners[4];
        projection.Corners(Faces[i], corners);
        Gdiplus::GraphicsPath path;
        path.AddPolygon(corners, 4);
        if (path.IsVisible(float(point.x), float(point.y))) return i;
    }
    return -1;
}

Gdiplus::Color Gdi(COLORREF c, BYTE alpha = 255) { return {alpha, GetRValue(c), GetGValue(c), GetBValue(c)}; }

void PaintCube(App& app, HWND window, HDC target) {
    RECT area{};
    GetClientRect(window, &area);
    const int size = area.right;
    // Paint off-screen so the cube never flickers while it spins.
    const HDC dc = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target, size, area.bottom);
    const auto previous = SelectObject(dc, bitmap);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        const auto bg = app.palette.background;
        // Continue the canvas backdrop gradient (see DrawBackdrop) behind the cube.
        RECT canvas{};
        GetClientRect(app.canvas, &canvas);
        POINT offset{};
        MapWindowPoints(window, app.canvas, &offset, 1);
        const auto shade = [&](int y) {
            const double t = std::clamp(double(offset.y + y) / std::max(1L, canvas.bottom), 0.0, 1.0);
            const auto lerp = [t](int value, int top, int bottom) {
                return BYTE(std::clamp(int(std::lround(value + top + (bottom - top) * t)), 0, 255));
            };
            return Gdiplus::Color(255, lerp(GetRValue(bg), 22, -8), lerp(GetGValue(bg), 24, -8),
                                  lerp(GetBValue(bg), 28, -8));
        };
        Gdiplus::LinearGradientBrush backdrop(Gdiplus::Point(0, -1), Gdiplus::Point(0, area.bottom + 1),
                                              shade(0), shade(area.bottom));
        // The gradient only exists while a model is drawn; otherwise the canvas is a flat colour.
        Gdiplus::SolidBrush flat(Gdi(bg));
        if (app.gpuModel) g.FillRectangle(&backdrop, -1, -1, size + 2, area.bottom + 2);
        else g.FillRectangle(&flat, -1, -1, size + 2, area.bottom + 2);
        const bool dark = 299 * GetRValue(bg) + 587 * GetGValue(bg) + 114 * GetBValue(bg) < 128000;
        // Soft disc behind the cube.
        Gdiplus::SolidBrush disc(dark ? Gdiplus::Color(28, 255, 255, 255) : Gdiplus::Color(20, 0, 0, 0));
        const float inset = size * 0.06f;
        g.FillEllipse(&disc, inset, inset, size - 2 * inset, size - 2 * inset);

        const CubeProjection projection(app.view, area);
        constexpr float Local = 50;   // label space: [-Local, Local] square per face
        if (!app.cubeFont) {
            app.cubeFamily = std::make_unique<Gdiplus::FontFamily>(lang::Text(IDS_FONT).c_str());
            app.cubeFont = std::make_unique<Gdiplus::Font>(app.cubeFamily.get(), 46.f, Gdiplus::FontStyleBold,
                                                           Gdiplus::UnitPixel);
            app.cubeFormat = std::make_unique<Gdiplus::StringFormat>();
            app.cubeFormat->SetAlignment(Gdiplus::StringAlignmentCenter);
            app.cubeFormat->SetLineAlignment(Gdiplus::StringAlignmentCenter);
        }
        const auto& font = *app.cubeFont;
        const auto& centered = *app.cubeFormat;
        Gdiplus::Pen edge(Gdiplus::Color(150, 20, 24, 30), 1.2f);
        edge.SetLineJoin(Gdiplus::LineJoinRound);
        for (int i = 0; i < int(ARRAYSIZE(Faces)); ++i) {
            const auto& face = Faces[i];
            const double facing = projection.Facing(face);
            if (facing <= 0.001) continue;
            Gdiplus::PointF corners[4];
            projection.Corners(face, corners);
            const int tint = int(facing * 40);
            const bool hot = i == app.hoverFace;
            Gdiplus::SolidBrush fill(hot ? Gdi(ui.accent)
                                         : Gdiplus::Color(255, BYTE(150 + tint), BYTE(158 + tint), BYTE(170 + tint)));
            g.FillPolygon(&fill, corners, 4);
            g.DrawPolygon(&edge, corners, 4);
            if (facing < 0.12) continue;
            // Map the label square onto the face so the text turns and foreshortens with it.
            double center[3]{};
            center[face.axis] = face.sign;
            const auto c = projection.Point(center);
            const auto r = projection.Vector(face.right);
            const auto u = projection.Vector(face.up);
            Gdiplus::Matrix transform(r.X / Local, r.Y / Local, -u.X / Local, -u.Y / Local, c.X, c.Y);
            g.SetTransform(&transform);
            const BYTE alpha = BYTE(std::clamp((facing - 0.12) / 0.25, 0.0, 1.0) * 255);
            Gdiplus::SolidBrush ink(Gdi(InkOnLight, alpha));
            // Longer labels (English) are scaled down to fit the face.
            const auto label = lang::Text(face.label);
            Gdiplus::RectF bounds;
            g.MeasureString(label.c_str(), -1, &font, Gdiplus::PointF(0, 0), &bounds);
            const float fit = std::min(1.f, 1.7f * Local / std::max(bounds.Width, 1.f));
            g.ScaleTransform(fit, fit);
            g.DrawString(label.c_str(), -1, &font, Gdiplus::RectF(-Local / fit, -Local / fit, 2 * Local / fit, 2 * Local / fit),
                         &centered, &ink);
            g.ResetTransform();
        }
        if (GetFocus() == window) {
            Gdiplus::Pen focus(Gdi(ui.accent), 1.5f);
            g.DrawEllipse(&focus, inset, inset, size - 2 * inset, size - 2 * inset);
        }
    }
    BitBlt(target, 0, 0, size, area.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

LRESULT CALLBACK CubeProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app) return DefWindowProcW(window, msg, wp, lp);
    if (msg == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        TrackMouseEvent(&track);
        const int face = CubeFaceAt(*app, window, {short(LOWORD(lp)), short(HIWORD(lp))});
        if (face != app->hoverFace) {
            app->hoverFace = face;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    if (msg == WM_MOUSELEAVE) {
        app->hoverFace = -1;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        PaintCube(*app, window, dc);
        EndPaint(window, &paint);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        const int face = CubeFaceAt(*app, window, {short(LOWORD(lp)), short(HIWORD(lp))});
        if (face >= 0) {
            SetFocus(window);
            PickFace(*app, Faces[face]);
        }
        return 0;
    }
    if (msg == WM_CONTEXTMENU || (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_SPACE))) {
        const HMENU menu = CreatePopupMenu();
        if (!menu) return 0;
        for (UINT i = 0; i < ARRAYSIZE(Faces); ++i)
            AppendMenuW(menu, MF_STRING, i + 1, lang::Text(Faces[i].label).c_str());
        RECT anchor{};
        GetWindowRect(window, &anchor);
        const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN,
                                           anchor.right, anchor.bottom, 0, app->window, nullptr);
        DestroyMenu(menu);
        if (choice >= 1 && choice <= ARRAYSIZE(Faces)) PickFace(*app, Faces[choice - 1]);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(window, nullptr, FALSE);
    return DefWindowProcW(window, msg, wp, lp);
}

// ---- Parts panel ------------------------------------------------------------------------------
// Shown on the left of the view when a file holds several parts, or carries colours we did not
// load. Clicking a part shows only that part and frames it; "全部顯示" brings everything back.

struct PartsLayout {
    int pad, sliced, notice, header, row;
    int rowsTop;        // y of the first row, before scrolling
    int rows;           // number of rows ("全部顯示" + parts), 0 when no list
    int contentHeight;  // full height of the panel content
};

bool CanLoadColors(const App& app) {
    return app.hasColor && !app.colorsLoaded && (!app.colorsRequested || app.colorError);
}

PartsLayout MeasureParts(const App& app) {
    PartsLayout l{app.Px(8), app.sliced ? app.Px(47) : 0,
                  app.hasColor ? app.Px(CanLoadColors(app) ? 84 : 54) : 0,
                  0, app.Px(32), 0, 0, 0};
    if (app.partList.size() > 1) {
        l.header = app.Px(28);
        l.rows = int(app.partList.size()) + 1;
    }
    l.rowsTop = l.pad + l.sliced + l.notice + l.header;
    l.contentHeight = l.rowsTop + l.rows * l.row + l.pad;
    return l;
}

void LayoutParts(App& app) {
    if (!app.parts) return;
    const bool show = app.faces > 0 && (app.partList.size() > 1 || app.hasColor || app.sliced);
    if (!show) {
        ShowWindow(app.parts, SW_HIDE);
        return;
    }
    RECT canvas{};
    GetWindowRect(app.canvas, &canvas);
    MapWindowPoints(nullptr, app.window, reinterpret_cast<POINT*>(&canvas), 2);
    const auto l = MeasureParts(app);
    const int margin = app.Px(12);
    const int height = std::min(l.contentHeight, int(canvas.bottom - canvas.top) - 2 * margin);
    const int maxScroll = std::max(0, l.contentHeight - height);
    app.partsScroll = std::clamp(app.partsScroll, 0, maxScroll);
    SetWindowPos(app.parts, HWND_TOP, canvas.left + margin, canvas.top + margin, app.Px(240), std::max(0, height),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (CanLoadColors(app)) {
        const int y = l.pad + l.sliced + app.Px(47) - app.partsScroll;
        SetWindowTextW(app.loadColor, lang::Text(app.loading ? IDS_LOADING_COLORS : IDS_LOAD_COLORS).c_str());
        EnableWindow(app.loadColor, !app.loading);
        SetWindowPos(app.loadColor, HWND_TOP, app.Px(28), y, app.Px(100), app.Px(27),
                     SWP_NOACTIVATE | (y + app.Px(27) > 0 && y < height ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    } else {
        ShowWindow(app.loadColor, SW_HIDE);
    }
    InvalidateRect(app.parts, nullptr, FALSE);
}

void SelectPart(App& app, int index) {
    if (index == app.selectedPart) return;
    app.selectedPart = index;
    StopAnimation(app);
    // Show the part as if it had been opened on its own: centred and framed, same viewing angle.
    app.view = {app.view.yaw, app.view.pitch, 1, 0, 0};
    Refresh(app);
}

// Row under a client-area point: -1 for "全部顯示", 0.. for parts, -2 for none.
int PartAt(const App& app, int y) {
    const auto l = MeasureParts(app);
    if (!l.rows) return -2;
    const int row = (y + app.partsScroll - l.rowsTop);
    if (row < 0) return -2;
    const int index = row / l.row;
    return index < l.rows ? index - 1 : -2;
}

std::wstring Grouped(size_t value) {
    std::wstring text = std::to_wstring(value);
    for (int i = int(text.size()) - 3; i > 0; i -= 3) text.insert(size_t(i), 1, L',');
    return text;
}

void PaintParts(App& app, HWND window, HDC target) {
    RECT area{};
    GetClientRect(window, &area);
    const int width = area.right, height = area.bottom;
    if (width <= 0 || height <= 0) return;
    const HDC dc = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
    const auto previous = SelectObject(dc, bitmap);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        const auto bg = app.palette.background;
        const bool dark = 299 * GetRValue(bg) + 587 * GetGValue(bg) + 114 * GetBValue(bg) < 128000;
        // Continue the view's backdrop gradient, then lay a translucent card over it.
        RECT canvas{};
        GetClientRect(app.canvas, &canvas);
        POINT offset{};
        MapWindowPoints(window, app.canvas, &offset, 1);
        float top[3], bottom[3];
        render::Backdrop(bg, top, bottom);
        const auto shade = [&](int y) {
            const float t = std::clamp(float(offset.y + y) / float(std::max(1L, canvas.bottom)), 0.f, 1.f);
            return Gdiplus::Color(255, BYTE((top[0] + (bottom[0] - top[0]) * t) * 255),
                                  BYTE((top[1] + (bottom[1] - top[1]) * t) * 255),
                                  BYTE((top[2] + (bottom[2] - top[2]) * t) * 255));
        };
        Gdiplus::LinearGradientBrush backdrop(Gdiplus::Point(0, -1), Gdiplus::Point(0, height + 1), shade(0), shade(height));
        g.FillRectangle(&backdrop, -1, -1, width + 2, height + 2);

        const float radius = float(app.Px(8));
        Gdiplus::GraphicsPath card;
        const Gdiplus::RectF box(0.5f, 0.5f, float(width) - 1.5f, float(height) - 1.5f);
        card.AddArc(box.X, box.Y, 2 * radius, 2 * radius, 180, 90);
        card.AddArc(box.GetRight() - 2 * radius, box.Y, 2 * radius, 2 * radius, 270, 90);
        card.AddArc(box.GetRight() - 2 * radius, box.GetBottom() - 2 * radius, 2 * radius, 2 * radius, 0, 90);
        card.AddArc(box.X, box.GetBottom() - 2 * radius, 2 * radius, 2 * radius, 90, 90);
        card.CloseFigure();
        Gdiplus::SolidBrush cardFill(dark ? Gdiplus::Color(150, 10, 16, 26) : Gdiplus::Color(170, 255, 255, 255));
        g.FillPath(&cardFill, &card);
        Gdiplus::Pen cardEdge(dark ? Gdiplus::Color(40, 255, 255, 255) : Gdiplus::Color(40, 0, 0, 0), 1);
        g.DrawPath(&cardEdge, &card);
        g.SetClip(&card);

        if (!app.partsFont) {
            app.partsFamily = std::make_unique<Gdiplus::FontFamily>(lang::Text(IDS_FONT).c_str());
            app.partsFont = std::make_unique<Gdiplus::Font>(app.partsFamily.get(), float(app.Px(13)),
                                                            Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            app.partsBold = std::make_unique<Gdiplus::Font>(app.partsFamily.get(), float(app.Px(13)),
                                                            Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            app.partsSmall = std::make_unique<Gdiplus::Font>(app.partsFamily.get(), float(app.Px(11)),
                                                             Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        }
        Gdiplus::SolidBrush primary(Gdi(dark ? PaperOnDark : InkOnLight));
        Gdiplus::SolidBrush secondary(Gdi(dark ? PencilOnDark : PencilOnLight));
        Gdiplus::StringFormat leftText, rightText;
        leftText.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        leftText.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        leftText.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        rightText.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        rightText.SetAlignment(Gdiplus::StringAlignmentFar);
        rightText.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        const auto l = MeasureParts(app);
        const float inset = float(app.Px(12));
        const float scroll = float(app.partsScroll);
        if (l.sliced) {
            const float y = float(l.pad) - scroll;
            g.DrawString(lang::Text(IDS_SLICED_TITLE).c_str(), -1, app.partsBold.get(),
                         Gdiplus::RectF(inset, y + float(app.Px(3)), float(width) - 2 * inset, float(app.Px(22))),
                         &leftText, &primary);
            g.DrawString(lang::Text(IDS_SLICED_DETAIL).c_str(), -1, app.partsSmall.get(),
                         Gdiplus::RectF(inset, y + float(app.Px(24)), float(width) - 2 * inset, float(app.Px(20))),
                         &leftText, &secondary);
        }
        if (l.notice) {
            const float y = float(l.pad + l.sliced) - scroll;
            const float dot = float(app.Px(8));
            // Filled green: colours shown. Amber ring: colours available, waiting for "載入顏色".
            if (app.colorsLoaded) {
                Gdiplus::SolidBrush indicator(Gdiplus::Color(255, 100, 207, 148));
                g.FillEllipse(&indicator, inset, y + float(app.Px(11)), dot, dot);
            } else {
                Gdiplus::Pen ring(Gdi(dark ? ui.accent : RGB(166, 96, 0)), float(app.Px(2)) * 0.75f);
                g.DrawEllipse(&ring, inset + 0.75f, y + float(app.Px(11)) + 0.75f, dot - 1.5f, dot - 1.5f);
            }
            g.DrawString(lang::Text(IDS_HAS_COLOR).c_str(), -1, app.partsBold.get(),
                         Gdiplus::RectF(inset + dot + float(app.Px(8)), y + float(app.Px(3)), float(width) - 2 * inset, float(app.Px(22))),
                         &leftText, &primary);
            const auto status = lang::Text(app.colorsLoaded ? IDS_COLOR_LOADED
                                           : app.colorError ? IDS_COLOR_FAILED
                                           : app.colorsRequested ? IDS_COLOR_NONE
                                           : IDS_COLOR_SHAPE_ONLY);
            g.DrawString(status.c_str(), -1, app.partsSmall.get(),
                         Gdiplus::RectF(inset + dot + float(app.Px(8)), y + float(app.Px(24)), float(width) - 2 * inset - dot, float(app.Px(20))),
                         &leftText, &secondary);
            if (l.rows) {
                Gdiplus::Pen divider(dark ? Gdiplus::Color(36, 255, 255, 255) : Gdiplus::Color(36, 0, 0, 0), 1);
                const float line = float(l.pad + l.sliced + l.notice) - scroll - 0.5f;
                g.DrawLine(&divider, inset, line, float(width) - inset, line);
            }
        }
        if (l.rows) {
            const float y = float(l.pad + l.sliced + l.notice) - scroll;
            g.DrawString(lang::Text(IDS_OBJECTS_HEADER, {std::to_wstring(app.partList.size())}).c_str(), -1, app.partsSmall.get(),
                         Gdiplus::RectF(inset, y, float(width) - 2 * inset, float(l.header)), &leftText, &secondary);
            for (int r = 0; r < l.rows; ++r) {
                const int index = r - 1;
                const float rowTop = float(l.rowsTop + r * l.row) - scroll;
                if (rowTop + l.row < 0 || rowTop > height) continue;
                const Gdiplus::RectF rowBox(float(app.Px(6)), rowTop + 1, float(width - app.Px(12)), float(l.row - 2));
                const bool selected = index == app.selectedPart, hover = index == app.partsHover;
                if (selected || hover) {
                    Gdiplus::SolidBrush highlight(selected ? Gdi(ui.accent, BYTE(dark ? 46 : 70))
                                                           : (dark ? Gdiplus::Color(22, 255, 255, 255) : Gdiplus::Color(18, 0, 0, 0)));
                    g.FillRectangle(&highlight, rowBox);
                }
                if (selected) {
                    Gdiplus::SolidBrush accent(Gdi(ui.accent));
                    g.FillRectangle(&accent, rowBox.X, rowBox.Y + 4, 3.f, rowBox.Height - 8);
                }
                const std::wstring name = index < 0 ? lang::Text(IDS_SHOW_ALL) : app.partList[size_t(index)].name;
                const size_t faces = index < 0 ? app.faces : app.partList[size_t(index)].count;
                const std::wstring count = lang::Text(IDS_FACES_SHORT, {Grouped(faces)});
                const float countWidth = float(app.Px(78));
                g.DrawString(name.c_str(), -1, selected || index < 0 ? app.partsBold.get() : app.partsFont.get(),
                             Gdiplus::RectF(inset, rowTop, float(width) - 2 * inset - countWidth, float(l.row)), &leftText, &primary);
                g.DrawString(count.c_str(), -1, app.partsSmall.get(),
                             Gdiplus::RectF(float(width) - inset - countWidth, rowTop, countWidth, float(l.row)), &rightText, &secondary);
            }
        }
        g.ResetClip();
    }
    BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

LRESULT CALLBACK PartsProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) == LoadColorButton && HIWORD(wp) == BN_CLICKED && !app->loading && CanLoadColors(*app))
            OpenModel(*app, app->path, app->extendedLoad, true);
        return 0;
    case WM_DRAWITEM:
        return SendMessageW(app->window, msg, wp, lp);
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        PaintParts(*app, window, dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        TrackMouseEvent(&track);
        const int row = PartAt(*app, short(HIWORD(lp)));
        const int hover = row >= -1 ? row : -2;
        if (hover != app->partsHover) {
            app->partsHover = hover;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        app->partsHover = -2;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        const int row = PartAt(*app, short(HIWORD(lp)));
        if (row >= -1) SelectPart(*app, row);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        RECT area{};
        GetClientRect(window, &area);
        const int maxScroll = std::max(0, MeasureParts(*app).contentHeight - int(area.bottom));
        app->partsScroll = std::clamp(app->partsScroll - GET_WHEEL_DELTA_WPARAM(wp) * app->Px(32) / 120, 0, maxScroll);
        LayoutParts(*app);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

LRESULT CALLBACK CanvasProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        if (app->surface) MoveWindow(app->surface, 0, 0, LOWORD(lp), HIWORD(lp), FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT bounds{};
        GetClientRect(window, &bounds);
        try {
            PaintCanvas(*app, dc, bounds);
        } catch (const std::exception&) {
            FillRect(dc, &bounds, app->panelBrush);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        if (app->faces > 0) {
            app->drag = msg;
            app->last = {short(LOWORD(lp)), short(HIWORD(lp))};
            SetFocus(window);
            SetCapture(window);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (app->drag && GetCapture() == window) {
            const POINT current{short(LOWORD(lp)), short(HIWORD(lp))};
            const double dx = current.x - app->last.x, dy = current.y - app->last.y;
            StopAnimation(*app);
            if (app->drag == WM_LBUTTONDOWN) {
                // Free orbit: pitch may go over the top. Once upside down, horizontal
                // dragging is mirrored so the model still follows the mouse.
                const double turn = std::cos(app->view.pitch) < 0 ? -dx : dx;
                app->view.yaw = std::remainder(app->view.yaw + turn * 0.009, FullTurn);
                app->view.pitch = std::remainder(app->view.pitch + dy * 0.009, FullTurn);
                InvalidateRect(app->cube, nullptr, FALSE);
            } else {
                RECT rect{};
                GetClientRect(window, &rect);
                app->view.panX = std::clamp(app->view.panX + dx / std::max(1L, rect.right), -50.0, 50.0);
                app->view.panY = std::clamp(app->view.panY + dy / std::max(1L, rect.bottom), -50.0, 50.0);
            }
            app->last = current;
            RedrawModel(*app);
        }
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        if (GetCapture() == window) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED: app->drag = 0; return 0;
    case WM_LBUTTONDBLCLK: Reset(*app); return 0;
    case WM_MOUSEWHEEL:
        StopAnimation(*app);
        app->view.zoom = std::clamp(app->view.zoom * std::pow(1.15, GET_WHEEL_DELTA_WPARAM(wp) / 120.0), 0.05, 100.0);
        RedrawModel(*app);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        DestroySurface(*app);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

void Layout(App& app) {
    RECT box{};
    GetClientRect(app.window, &box);
    const int w = box.right, h = box.bottom;
    // Header 56 px, status bar 36 px; the viewport takes the rest.
    const int canvasTop = app.Px(56), canvasHeight = std::max(0, h - app.Px(92));
    const int buttonsY = canvasTop + canvasHeight / 2 + app.Px(96);   // under the canvas message
    // Header buttons fit their labels, right-aligned: open, reset, settings.
    const auto width = [&](unsigned id) { return TextWidth(app.window, app.strongFont, lang::Text(id)) + app.Px(32); };
    const int settingsW = width(IDS_SETTINGS), resetW = width(IDS_RESET_VIEW), openW = width(IDS_OPEN_MODEL);
    const int settingsX = w - app.Px(16) - settingsW, resetX = settingsX - app.Px(8) - resetW,
              openX = resetX - app.Px(8) - openW;
    // Move everything in one batch and without copying the old pixels: during a resize, copied
    // pixels of one owner-drawn button would otherwise land on another (the light-blue "開啟模型"
    // smearing over "重設視角"). Each control is repainted from scratch instead.
    struct Placement { HWND window; HWND after; int x, y, cx, cy; };
    const Placement placements[] = {
        {app.open, nullptr, openX, app.Px(12), openW, app.Px(32)},
        {app.reset, nullptr, resetX, app.Px(12), resetW, app.Px(32)},
        {app.settings, nullptr, settingsX, app.Px(12), settingsW, app.Px(32)},
        {app.canvas, nullptr, 0, canvasTop, w, canvasHeight},
        {app.confirm, HWND_TOP, w / 2 - app.Px(106), buttonsY, app.Px(100), app.Px(32)},
        {app.cancelLoad, HWND_TOP, w / 2 + app.Px(6), buttonsY, app.Px(100), app.Px(32)},
        {app.cube, HWND_TOP, w - app.Px(122), canvasTop + app.Px(10), app.Px(110), app.Px(110)},
    };
    const auto flags = [](const Placement& p) {
        return UINT(SWP_NOACTIVATE | SWP_NOCOPYBITS | (p.after ? 0 : SWP_NOZORDER));
    };
    HDWP batch = BeginDeferWindowPos(int(std::size(placements)));
    for (const auto& p : placements)
        if (batch && p.window) batch = DeferWindowPos(batch, p.window, p.after, p.x, p.y, p.cx, p.cy, flags(p));
    if (!batch || !EndDeferWindowPos(batch)) {   // fall back to moving them one by one
        for (const auto& p : placements)
            if (p.window) SetWindowPos(p.window, p.after, p.x, p.y, p.cx, p.cy, flags(p));
    }
    LayoutParts(app);
    RedrawWindow(app.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// One family, three styles: body, body semibold (buttons, values) and the 20 px headline.
void Fonts(App& app) {
    for (HFONT font : {app.bodyFont, app.strongFont, app.titleFont}) if (font) DeleteObject(font);
    const auto face = lang::Text(IDS_FONT);
    const auto make = [&](int size, int weight) {
        return CreateFontW(-app.Px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, face.c_str());
    };
    app.bodyFont = make(14, FW_NORMAL);
    app.strongFont = make(14, FW_SEMIBOLD);
    app.titleFont = make(20, FW_SEMIBOLD);
}

// Applies a language change: fonts (each language has its own), control captions, and the
// open model, reloaded so object names and messages follow the new language.
void Retranslate(App& app) {
    Fonts(app);
    app.cubeFont.reset();
    app.cubeFamily.reset();
    app.partsFont.reset();
    app.partsBold.reset();
    app.partsSmall.reset();
    app.partsFamily.reset();
    const std::pair<HWND, unsigned> captions[] = {
        {app.confirm, IDS_CONFIRM_LOAD}, {app.cancelLoad, IDS_CANCEL}, {app.open, IDS_OPEN_MODEL},
        {app.reset, IDS_RESET_VIEW}, {app.settings, IDS_SETTINGS}, {app.cube, IDS_VIEW_CUBE},
        {app.loadColor, app.loading ? IDS_LOADING_COLORS : IDS_LOAD_COLORS}};
    for (const auto& [control, id] : captions) SetWindowTextW(control, lang::Text(id).c_str());
    if (app.confirmPending) {
        app.message = OversizeMessage(app.oversizeFaces, app.oversizeBytes);
    } else if (!app.path.empty() && !app.loading) {
        app.keepView = true;
        OpenModel(app, app.path, app.extendedLoad);
    }
    LayoutParts(app);
    RedrawWindow(app.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    Refresh(app);
}

// ---- Chrome: buttons, header, status bar ------------------------------------------------------

// Applies the theme: chrome colours, the view background, the title bar. Only colours change, so
// this is a repaint; nothing is reloaded. The model colour is left alone.
void ApplyTheme(App& app) {
    ui = stl::MakeTheme(stl::ThemeMode(app.themeMode), app.customBackground);
    app.palette.background = ui.view;
    if (app.panelBrush) DeleteObject(app.panelBrush);
    app.panelBrush = CreateSolidBrush(ui.chrome);
    // Title bar in the chrome colour (Windows 11); dark or light title bar on Windows 10.
    const BOOL darkTitle = ui.dark;
    DwmSetWindowAttribute(app.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkTitle, sizeof(darkTitle));
    const COLORREF caption = ui.chrome, captionText = ui.text;
    DwmSetWindowAttribute(app.window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(app.window, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    RedrawWindow(app.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    Refresh(app);
    UpdateSettings(app);
}


// Hover feedback for the owner-drawn buttons.
LRESULT CALLBACK ButtonHoverProc(HWND button, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto& app = *reinterpret_cast<App*>(data);
    if (msg == WM_MOUSEMOVE && app.hotButton != button) {
        if (app.hotButton) InvalidateRect(app.hotButton, nullptr, FALSE);
        app.hotButton = button;
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        TrackMouseEvent(&track);
        InvalidateRect(button, nullptr, FALSE);
    } else if (msg == WM_MOUSELEAVE && app.hotButton == button) {
        app.hotButton = nullptr;
        InvalidateRect(button, nullptr, FALSE);
    }
    return DefSubclassProc(button, msg, wp, lp);
}

void RoundedRect(Gdiplus::GraphicsPath& path, Gdiplus::RectF box, float radius) {
    path.AddArc(box.X, box.Y, 2 * radius, 2 * radius, 180, 90);
    path.AddArc(box.GetRight() - 2 * radius, box.Y, 2 * radius, 2 * radius, 270, 90);
    path.AddArc(box.GetRight() - 2 * radius, box.GetBottom() - 2 * radius, 2 * radius, 2 * radius, 0, 90);
    path.AddArc(box.X, box.GetBottom() - 2 * radius, 2 * radius, 2 * radius, 90, 90);
    path.CloseFigure();
}

// Open and "load anyway" are the amber main actions; the others are quiet outlined buttons.
// "載入顏色" sits on the objects card as a square chip with an amber edge: an action is waiting.
void DrawButton(App& app, const DRAWITEMSTRUCT& item) {
    const bool main = item.CtlID == OpenButton || item.CtlID == ConfirmButton;
    const bool chip = item.CtlID == LoadColorButton;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool hot = item.hwndItem == app.hotButton && !disabled;
    const bool onViewport = item.CtlID == ConfirmButton || item.CtlID == CancelLoadButton;
    const RECT& r = item.rcItem;
    {
        Gdiplus::Graphics g(item.hDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const bool darkView = stl::IsDarkColor(app.palette.background);
        Gdiplus::SolidBrush under(Gdi(onViewport ? app.palette.background
                                      : chip ? (darkView ? RGB(24, 29, 36) : RGB(241, 243, 246)) : ui.chrome));
        g.FillRectangle(&under, -1, -1, int(r.right) + 2, int(r.bottom) + 2);
        const Gdiplus::RectF box(0.5f, 0.5f, float(r.right) - 1.5f, float(r.bottom) - 1.5f);
        Gdiplus::GraphicsPath shape;
        RoundedRect(shape, box, chip ? 0.5f : float(app.Px(6)));
        if (main) {
            Gdiplus::SolidBrush fill(Gdi(pressed ? ui.accentPressed : hot ? ui.accentHover : ui.accent));
            g.FillPath(&fill, &shape);
        } else {
            if (pressed || hot) {
                Gdiplus::SolidBrush fill(Gdi(pressed ? (ui.dark ? RGB(58, 68, 80) : RGB(198, 204, 212)) : ui.rule));
                g.FillPath(&fill, &shape);
            }
            Gdiplus::Pen edge(Gdi(chip && !disabled ? (darkView ? ui.accent : RGB(166, 96, 0)) : ui.rule), 1);
            g.DrawPath(&edge, &shape);
        }
        if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
            Gdiplus::GraphicsPath ring;
            RoundedRect(ring, Gdiplus::RectF(2.5f, 2.5f, float(r.right) - 5.5f, float(r.bottom) - 5.5f),
                        chip ? 0.5f : float(app.Px(4)));
            Gdiplus::Pen focus(Gdi(main ? ui.ink : ui.accentText), 1.5f);
            g.DrawPath(&focus, &ring);
        }
    }
    const auto label = lang::Text(chip ? (app.loading ? IDS_LOADING_COLORS : IDS_LOAD_COLORS)
                                  : item.CtlID == OpenButton ? IDS_OPEN_MODEL : item.CtlID == ConfirmButton ? IDS_CONFIRM_LOAD
                                  : item.CtlID == CancelLoadButton ? IDS_CANCEL : item.CtlID == ResetButton ? IDS_RESET_VIEW
                                  : IDS_SETTINGS);
    DrawTextLine(item.hDC, label, r, app.strongFont,
                 main ? ui.ink : disabled ? (ui.dark ? RGB(98, 108, 120) : RGB(160, 167, 176))
                 : chip ? (stl::IsDarkColor(app.palette.background) ? ui.accent : RGB(166, 96, 0)) : ui.text,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// The open file is the headline; the product name stays small beside it.
void PaintHeader(App& app, HDC dc) {
    RECT open{};
    GetWindowRect(app.open, &open);
    MapWindowPoints(nullptr, app.window, reinterpret_cast<POINT*>(&open), 2);
    RECT line{app.Px(20), 0, open.left - app.Px(20), app.Px(56)};
    if (app.filename.empty()) {
        DrawTextLine(dc, L"STL Quick View", line, app.titleFont, ui.text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        return;
    }
    DrawTextLine(dc, L"STL Quick View", line, app.bodyFont, ui.muted, DT_SINGLELINE | DT_VCENTER);
    line.left += TextWidth(app.window, app.bodyFont, L"STL Quick View") + app.Px(16);
    if (line.left < line.right)
        DrawTextLine(dc, app.filename, line, app.titleFont, ui.text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// Status bar: separate fields divided by short rules. The size comes first, its X, Y and Z in the
// colours of the axes in the view; the renderer sits at the right end.
void PaintStatus(App& app, HDC dc, RECT bar) {
    struct Run { std::wstring text; HFONT font; COLORREF color; };
    std::vector<std::vector<Run>> fields;
    std::wstring rightText;
    if (app.faces > 0) {
        const bool single = app.selectedPart >= 0 && size_t(app.selectedPart) < app.partList.size();
        const auto* part = single ? &app.partList[size_t(app.selectedPart)] : nullptr;
        if (part) fields.push_back({{part->name, app.strongFont, ui.text}});
        const double dims[3] = {part ? part->size[0] : app.mesh.width, part ? part->size[1] : app.mesh.depth,
                                part ? part->size[2] : app.mesh.height};
        const wchar_t* suffix = UnitSuffix(app);   // a unit stated in the file (3MF) wins over the setting
        std::vector<Run> size;
        for (int axis = 0; axis < 3; ++axis) {
            const auto* c = render::AxisColors[axis];
            wchar_t value[64]{};
            swprintf_s(value, L" %.5g%ls", dims[axis], axis < 2 ? L"    " : L"");
            size.push_back({std::wstring(1, render::AxisNames[axis]), app.strongFont,
                            RGB(BYTE(c[0] * 255), BYTE(c[1] * 255), BYTE(c[2] * 255))});
            size.push_back({value, app.bodyFont, ui.text});
        }
        if (*suffix) size.push_back({suffix, app.bodyFont, ui.muted});
        fields.push_back(std::move(size));
        fields.push_back({{lang::Text(IDS_FOOTER_FACES, {Grouped(part ? part->count : app.faces)}), app.bodyFont, ui.muted}});
        if (const auto grid = GridFor(app); grid.step > 0)
            fields.push_back({{lang::Text(IDS_FOOTER_GRID, {FormatLength(grid.step, EffectiveUnit(app)) + suffix}),
                               app.bodyFont, ui.muted}});
        std::wstring format = app.format;
        if (app.hasColor) format += lang::Text(app.colorsLoaded ? IDS_FOOTER_COLORS_LOADED : IDS_FOOTER_COLORS_AVAILABLE);
        fields.push_back({{format, app.bodyFont, ui.muted}});
        if (app.sliced) fields.push_back({{lang::Text(IDS_FOOTER_SLICED), app.bodyFont, ui.muted}});
        if (app.gpuModel) {
            rightText = app.renderer->Api();
            if (app.renderer->Software()) rightText += lang::Text(IDS_FOOTER_SOFTWARE);
        } else {
            rightText = lang::Text(IDS_FOOTER_CPU);
        }
    } else {
        // The mouse controls, one field each ("·" separates them in the text resource).
        const std::wstring all = lang::Text(IDS_FOOTER_HINT);
        for (size_t start = 0; start <= all.size();) {
            size_t end = all.find(L'·', start);
            if (end == std::wstring::npos) end = all.size();
            std::wstring piece = all.substr(start, end - start);
            while (!piece.empty() && iswspace(piece.front())) piece.erase(piece.begin());
            while (!piece.empty() && iswspace(piece.back())) piece.pop_back();
            if (!piece.empty()) fields.push_back({{piece, app.bodyFont, ui.muted}});
            start = end + 1;
        }
    }
    const int pad = app.Px(14);
    int limit = bar.right - app.Px(20);
    SetDCBrushColor(dc, ui.rule);
    const auto ruleBrush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    const auto divider = [&](int x) {
        const RECT mark{x, bar.top + app.Px(11), x + std::max(1, app.Px(1)), bar.bottom - app.Px(11)};
        FillRect(dc, &mark, ruleBrush);
    };
    if (!rightText.empty()) {
        const int w = TextWidth(app.window, app.bodyFont, rightText);
        DrawTextLine(dc, rightText, {limit - w, bar.top, limit, bar.bottom}, app.bodyFont, ui.muted, DT_SINGLELINE | DT_VCENTER);
        limit -= w + pad;
        divider(limit);
        limit -= pad;
    }
    int x = bar.left + app.Px(20);
    for (size_t f = 0; f < fields.size() && x < limit; ++f) {
        if (f) {
            if (x + 2 * pad >= limit) break;
            divider(x + pad);
            x += 2 * pad + std::max(1, app.Px(1));
        }
        for (const auto& run : fields[f]) {
            if (x >= limit) break;
            const int w = TextWidth(app.window, run.font, run.text);
            DrawTextLine(dc, run.text, {x, bar.top, std::min(x + w, limit), bar.bottom}, run.font, run.color,
                         DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
            x += w;
        }
    }
}

LRESULT CALLBACK MainProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_CREATE:
        app->window = window;
        app->dpi = GetDpiForWindow(window);
        ui = stl::MakeTheme(stl::ThemeMode(app->themeMode), app->customBackground);
        app->panelBrush = CreateSolidBrush(ui.chrome);
        Fonts(*app);
        app->canvas = CreateWindowExW(0, CanvasClass, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                     0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), app);
        app->confirm = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_CONFIRM_LOAD).c_str(), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                      0, 0, 0, 0, window, reinterpret_cast<HMENU>(INT_PTR(ConfirmButton)), nullptr, nullptr);
        app->cancelLoad = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_CANCEL).c_str(), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                         0, 0, 0, 0, window, reinterpret_cast<HMENU>(INT_PTR(CancelLoadButton)), nullptr, nullptr);
        app->open = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_OPEN_MODEL).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                   0, 0, 0, 0, window, reinterpret_cast<HMENU>(INT_PTR(OpenButton)), nullptr, nullptr);
        app->reset = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_RESET_VIEW).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                    0, 0, 0, 0, window, reinterpret_cast<HMENU>(INT_PTR(ResetButton)), nullptr, nullptr);
        app->settings = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_SETTINGS).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                      0, 0, 0, 0, window, reinterpret_cast<HMENU>(INT_PTR(SettingsButton)), nullptr, nullptr);
        app->cube = CreateWindowExW(0, CubeClass, lang::Text(IDS_VIEW_CUBE).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                    0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), app);
        app->parts = CreateWindowExW(WS_EX_CONTROLPARENT, PartsClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                     0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), app);
        if (!app->canvas || !app->open || !app->reset || !app->settings || !app->cube || !app->parts) return -1;
        app->loadColor = CreateWindowExW(0, L"BUTTON", lang::Text(IDS_LOAD_COLORS).c_str(), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                        0, 0, 0, 0, app->parts, reinterpret_cast<HMENU>(INT_PTR(LoadColorButton)),
                                        nullptr, nullptr);
        if (!app->loadColor) return -1;
        for (const HWND button : {app->open, app->reset, app->settings, app->confirm, app->cancelLoad, app->loadColor})
            SetWindowSubclass(button, ButtonHoverProc, 0, reinterpret_cast<DWORD_PTR>(app));
        ApplyTheme(*app);
        EnableWindow(app->reset, FALSE);
        DragAcceptFiles(window, TRUE);
        CreateRenderer(*app);
        return 0;
    case WM_SIZE: Layout(*app); return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = {app->Px(600), app->Px(340)};
        return 0;
    }
    case WM_DPICHANGED: {
        app->dpi = HIWORD(wp);
        Fonts(*app);
        const auto& rect = *reinterpret_cast<RECT*>(lp);
        SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        Layout(*app);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == OpenButton) Browse(*app);
        if (LOWORD(wp) == ConfirmButton && app->confirmPending) OpenModel(*app, app->path, true);
        if (LOWORD(wp) == CancelLoadButton && app->confirmPending) {
            ShowConfirm(*app, false);
            app->message = lang::Text(IDS_LOAD_CANCELLED);
            Refresh(*app);
        }
        if (LOWORD(wp) == ResetButton) Reset(*app);
        if (LOWORD(wp) == SettingsButton) Settings(*app);
        if (LOWORD(wp) == AxesCommand) ToggleAxes(*app);
        if (LOWORD(wp) == GridCommand) ToggleGrid(*app);
        if (LOWORD(wp) == PerspectiveCommand) TogglePerspective(*app);
        return 0;
    case WM_TIMER:
        if (wp == AnimTimer) StepAnimation(*app);
        return 0;
    case WM_SETTINGCHANGE:
        // Windows broadcasts "ImmersiveColorSet" when the app mode changes: one registry read,
        // and a repaint only when Automatic actually flips between dark and light.
        if (app->themeMode == stl::ThemeAuto && lp &&
            CompareStringOrdinal(reinterpret_cast<const wchar_t*>(lp), -1, L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL &&
            stl::SystemPrefersDark() != ui.dark)
            ApplyTheme(*app);
        return DefWindowProcW(window, msg, wp, lp);
    case RendererLost:
        RestartRenderer(*app);
        return 0;
    case LoadDone:
        FinishLoad(*app);
        return 0;
    case WM_MOUSEWHEEL:
        return SendMessageW(app->canvas, msg, wp, lp);
    case WM_DROPFILES: {
        auto drop = reinterpret_cast<HDROP>(wp);
        const UINT size = DragQueryFileW(drop, 0, nullptr, 0);
        std::wstring path(size + 1, L'\0');
        if (size && DragQueryFileW(drop, 0, path.data(), size + 1)) {
            path.resize(size);
            OpenModel(*app, std::move(path));
        }
        DragFinish(drop);
        return 0;
    }
    case WM_DRAWITEM:
        DrawButton(*app, *reinterpret_cast<DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT rect{};
        GetClientRect(window, &rect);
        FillRect(dc, &paint.rcPaint, app->panelBrush);
        PaintHeader(*app, dc);
        PaintStatus(*app, dc, {0, rect.bottom - app->Px(36), rect.right, rect.bottom});
        EndPaint(window, &paint);
        return 0;
    }
    case WM_DESTROY:
        app->cubeFont.reset();   // GDI+ objects must go before GdiplusShutdown
        app->cubeFamily.reset();
        app->cubeFormat.reset();
        app->partsFont.reset();
        app->partsBold.reset();
        app->partsSmall.reset();
        app->partsFamily.reset();
        DeleteObject(app->bodyFont);
        DeleteObject(app->strongFont);
        DeleteObject(app->titleFont);
        DeleteObject(app->panelBrush);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ULONG_PTR gdiplus{};
    const Gdiplus::GdiplusStartupInput gdiplusInput;
    if (Gdiplus::GdiplusStartup(&gdiplus, &gdiplusInput, nullptr) != Gdiplus::Ok) return 1;
    const HICON icon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
    WNDCLASSW canvas{CS_DBLCLKS, CanvasProc, 0, 0, instance, nullptr, arrow, nullptr, nullptr, CanvasClass};
    WNDCLASSW cube{0, CubeProc, 0, 0, instance, nullptr, LoadCursorW(nullptr, IDC_HAND), nullptr, nullptr, CubeClass};
    WNDCLASSW main{0, MainProc, 0, 0, instance, icon, arrow, nullptr, nullptr, AppClass};
    WNDCLASSW surface{CS_OWNDC, SurfaceProc, 0, 0, instance, nullptr, arrow, nullptr, nullptr, SurfaceClass};
    WNDCLASSW parts{0, PartsProc, 0, 0, instance, nullptr, arrow, nullptr, nullptr, PartsClass};
    if (!RegisterClassW(&canvas) || !RegisterClassW(&cube) || !RegisterClassW(&main) || !RegisterClassW(&surface) ||
        !RegisterClassW(&parts))
        return 1;
    App app;
    app.dpi = GetDpiForSystem();
    const HWND window = CreateWindowExW(0, AppClass, AppTitle,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
        app.Px(920), app.Px(660), nullptr, nullptr, instance, &app);
    if (!window) return 1;
    ShowWindow(window, show);
    int count{};
    if (auto** args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        if (count > 1) OpenModel(app, args[1]);
        LocalFree(args);
    }
    ACCEL shortcuts[] = {{FVIRTKEY | FCONTROL, 'O', OpenButton}, {FVIRTKEY, VK_HOME, ResetButton},
                         {FVIRTKEY, 'A', AxesCommand}, {FVIRTKEY, 'G', GridCommand},
                         {FVIRTKEY, 'P', PerspectiveCommand}};
    HACCEL keys = CreateAcceleratorTableW(shortcuts, ARRAYSIZE(shortcuts));
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (TranslateAcceleratorW(window, keys, &message)) continue;
        if ((message.message == WM_KEYDOWN && message.wParam == VK_TAB) &&
            IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DestroyAcceleratorTable(keys);
    Gdiplus::GdiplusShutdown(gdiplus);
    return static_cast<int>(message.wParam);
}
