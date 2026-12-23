#include "formats.h"
#include "render.h"
#include "strings.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>
#include <stdexcept>
#include <vector>

namespace {
// These CLSIDs are also used by the registration script.
constexpr GUID PreviewClsid{0x8fa42d75, 0x2473, 0x4d80, {0x93, 0xba, 0xd7, 0x3b, 0xe4, 0xa5, 0x77, 0xc2}};
constexpr GUID ThumbnailClsid{0x7746619e, 0x43c9, 0x4fd6, {0x8a, 0xac, 0x78, 0x7e, 0x3f, 0x39, 0x8a, 0xb1}};
constexpr GUID PlateThumbnailClsid{0xc3930db2, 0xad88, 0x4e7f, {0x92, 0x0b, 0x47, 0x54, 0x4e, 0x80, 0x5c, 0x39}};
constexpr uint64_t ShellBytes = 64ull * 1024 * 1024;
// A 3MF without a picture is rendered from its geometry, as long as it inflates to no more than this.
constexpr uint64_t ThumbnailUnpacked = 256ull * 1024 * 1024;
// Largest thumbnail we produce: pictures are never enlarged past their own size, renders stop here.
constexpr UINT MaxPictureSide = 1024, MaxRenderSide = 512;
constexpr stl::View Overview{0.65, 0.62};
constexpr int Supersample = 2;
// Pixels one picture may visit before Render stops: well above what layered models with large flat
// faces need, because stopping early leaves the picture unfinished. At worst about half a second.
constexpr uint64_t PixelBudget = 96'000'000;
// Explorer previews and thumbnails draw the viewer's default silver-grey model whatever model
// colour the user picked, so every file looks the same. Previews show the file's own colours over
// it unless that is turned off (ReadPreviewColors). The preview pane's background follows
// the viewer's theme (Automatic: the Windows app mode); thumbnails are transparent.
stl::Palette ShellPalette() { return {stl::ReadPalette().background, stl::Palette{}.model}; }
// Preview pane text for the background: "paper" or ink, and "pencil"; X/Y/Z in the axis colours.
COLORREF TextOn(COLORREF background) { return stl::IsDarkColor(background) ? RGB(236, 239, 242) : RGB(27, 32, 39); }
COLORREF MutedOn(COLORREF background) { return stl::IsDarkColor(background) ? RGB(150, 160, 172) : RGB(94, 104, 116); }

// Renders a fitted, anti-aliased overview. Transparent frames are premultiplied ARGB.
stl::Frame RenderOverview(const stl::Mesh& mesh, int side, double fill, bool transparent) {
    const auto view = stl::FitView(mesh, Overview, fill);
    const auto frame = stl::Render(mesh, side * Supersample, side * Supersample, view, stl::MaxFaces,
                                   PixelBudget, ShellPalette(), transparent);
    return stl::Downsample(frame, Supersample);
}
std::atomic<long> live{};

class RefCounted {
public:
    RefCounted() { ++live; }
protected:
    virtual ~RefCounted() { --live; }
    ULONG Retain() { return ++refs; }
    ULONG Drop() {
        const ULONG remaining = --refs;
        if (!remaining) delete this;
        return remaining;
    }
private:
    std::atomic<ULONG> refs{1};
};

class Input {
public:
    ~Input() { Clear(); }
    HRESULT Set(IStream* source) {
        if (!source) return E_POINTER;
        if (stream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        stream = source;
        stream->AddRef();
        return S_OK;
    }
    void Clear() {
        if (stream) stream->Release();
        stream = nullptr;
    }
    IStream* Get() const { return stream; }
    stl::Mesh Read() { return stl::Parse(ReadBytes(nullptr)); }

    // Reads the whole stream. `name` receives the file name when the host provides one, so the
    // format can be told from its extension.
    std::vector<char> ReadBytes(std::wstring* name) {
        if (!stream) throw std::runtime_error("No stream.");
        STATSTG stat{};
        if (FAILED(stream->Stat(&stat, name ? STATFLAG_DEFAULT : STATFLAG_NONAME)))
            throw std::runtime_error("No stream size.");
        if (stat.pwcsName) {
            if (name) *name = stat.pwcsName;
            CoTaskMemFree(stat.pwcsName);
        }
        if (stat.cbSize.QuadPart > ShellBytes) throw std::length_error("Preview exceeds 64 MiB.");
        LARGE_INTEGER start{};
        if (FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr))) throw std::runtime_error("Unseekable STL.");
        const auto length = static_cast<ULONG>(stat.cbSize.QuadPart);
        std::vector<char> bytes(length);
        for (ULONG offset = 0; offset < length;) {
            ULONG received{};
            const ULONG requested = std::min<ULONG>(length - offset, 1 << 20);
            if (FAILED(stream->Read(bytes.data() + offset, requested, &received)) || received == 0 ||
                received > requested) throw std::runtime_error("Incomplete STL stream.");
            offset += received;
        }
        return bytes;
    }
private:
    IStream* stream{};
};

class Preview final : public IPreviewHandler, public IInitializeWithStream, public IObjectWithSite,
                      private RefCounted {
public:
    IFACEMETHODIMP QueryInterface(REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (id == IID_IUnknown || id == IID_IPreviewHandler) *output = static_cast<IPreviewHandler*>(this);
        else if (id == IID_IInitializeWithStream) *output = static_cast<IInitializeWithStream*>(this);
        else if (id == IID_IObjectWithSite) *output = static_cast<IObjectWithSite*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return Retain(); }
    IFACEMETHODIMP_(ULONG) Release() override { return Drop(); }
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override { return input.Set(stream); }
    IFACEMETHODIMP SetWindow(HWND parentWindow, const RECT* client) override {
        if (!parentWindow || !client) return E_INVALIDARG;
        parent = parentWindow;
        if (window) SetParent(window, parent);
        return SetRect(client);
    }
    IFACEMETHODIMP SetRect(const RECT* client) override {
        if (!client) return E_POINTER;
        bounds = *client;
        if (window) {
            MoveWindow(window, bounds.left, bounds.top, std::max(0L, bounds.right - bounds.left),
                       std::max(0L, bounds.bottom - bounds.top), TRUE);
            InvalidateRect(window, nullptr, FALSE);
        }
        return S_OK;
    }
    IFACEMETHODIMP DoPreview() override {
        if (!parent || window) return E_UNEXPECTED;
        error.clear();
        caption.clear();
        background = ShellPalette().background;
        try {
            std::wstring name;
            const auto bytes = input.ReadBytes(&name);
            const auto model = LoadForPreview(name, bytes);
            if (model.mesh.triangles.empty()) throw std::runtime_error("No model geometry.");
            frame = RenderOverview(model.mesh, 400, 0.86, false);
            caption = Caption(model);
        } catch (const std::length_error&) {
            error = lang::Text(IDS_PREVIEW_FILE_TOO_LARGE);
        } catch (const stl::TooLarge&) {
            error = lang::Text(IDS_PREVIEW_TOO_MANY_FACES);
        } catch (...) {
            error = lang::Text(IDS_PREVIEW_FAILED);
        }
        input.Clear();
        window = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_CLIPSIBLINGS,
                                0, 0, 1, 1, parent, nullptr, nullptr, nullptr);
        if (!window) return HRESULT_FROM_WIN32(GetLastError());
        if (!SetWindowSubclass(window, Paint, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(window);
            window = nullptr;
            return E_FAIL;
        }
        SetRect(&bounds);
        ShowWindow(window, SW_SHOWNA);
        return S_OK;
    }
    IFACEMETHODIMP Unload() override {
        if (window) DestroyWindow(window);
        window = nullptr;
        input.Clear();
        frame = {};
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (!window) return S_FALSE;
        ::SetFocus(window);
        return S_OK;
    }
    IFACEMETHODIMP QueryFocus(HWND* focused) override {
        if (!focused) return E_POINTER;
        *focused = GetFocus();
        return S_OK;
    }
    IFACEMETHODIMP TranslateAccelerator(MSG* message) override {
        if (!message) return E_POINTER;
        IPreviewHandlerFrame* host{};
        if (!site || FAILED(site->QueryInterface(IID_PPV_ARGS(&host)))) return S_FALSE;
        const auto result = host->TranslateAccelerator(message);
        host->Release();
        return result;
    }
    IFACEMETHODIMP SetSite(IUnknown* newSite) override {
        if (newSite) newSite->AddRef();
        if (site) site->Release();
        site = newSite;
        return S_OK;
    }
    IFACEMETHODIMP GetSite(REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        return site ? site->QueryInterface(id, output) : E_FAIL;
    }
private:
    ~Preview() override { Unload(); SetSite(nullptr); }

    static LRESULT CALLBACK Paint(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                  UINT_PTR id, DWORD_PTR ref) {
        auto& preview = *reinterpret_cast<Preview*>(ref);
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(window, Paint, id);
            preview.window = nullptr;
        }
        if (message == WM_ERASEBKGND) return 1;
        if (message != WM_PAINT) return DefSubclassProc(window, message, wp, lp);
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        const COLORREF background = preview.background;
        SetDCBrushColor(dc, background);
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const UINT dpi = GetDpiForWindow(window) ? GetDpiForWindow(window) : 96;
        const auto font = [&](int weight) {
            return CreateFontW(-MulDiv(13, int(dpi), 96), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                               CLEARTYPE_QUALITY, 0, lang::Text(IDS_FONT).c_str());
        };
        const HFONT body = font(FW_NORMAL), strong = font(FW_SEMIBOLD);
        const auto previous = SelectObject(dc, body);
        SetBkMode(dc, TRANSPARENT);
        if (!preview.error.empty()) {
            InflateRect(&client, -14, 0);
            SetTextColor(dc, MutedOn(background));
            RECT textBounds = client;
            constexpr UINT wrap = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX;
            DrawTextW(dc, preview.error.c_str(), -1, &textBounds, wrap | DT_CALCRECT);
            client.top = std::max(0L, (client.bottom - textBounds.bottom) / 2);
            DrawTextW(dc, preview.error.c_str(), -1, &client, wrap);
        } else {
            // Model picture above, size caption below.
            const LONG captionHeight = preview.caption.empty() ? 0 : MulDiv(34, int(dpi), 96);
            const LONG side = std::max(0L, std::min(client.right, client.bottom - captionHeight));
            const LONG x = (client.right - side) / 2, y = std::max(0L, (client.bottom - captionHeight - side) / 2);
            const RECT output{x, y, x + side, y + side};
            SetStretchBltMode(dc, HALFTONE);
            stl::PaintFrame(dc, output, preview.frame);
            if (captionHeight) {
                // Centred runs, like the viewer's status bar.
                LONG total = 0;
                std::vector<LONG> widths;
                for (const auto& run : preview.caption) {
                    SelectObject(dc, run.strong ? strong : body);
                    SIZE size{};
                    GetTextExtentPoint32W(dc, run.text.c_str(), int(run.text.size()), &size);
                    widths.push_back(size.cx);
                    total += size.cx;
                }
                LONG left = std::max(8L, (client.right - total) / 2);
                const LONG top = y + side, bottom = std::min(client.bottom, y + side + captionHeight);
                for (size_t i = 0; i < preview.caption.size() && left < client.right - 8; ++i) {
                    const auto& run = preview.caption[i];
                    SelectObject(dc, run.strong ? strong : body);
                    SetTextColor(dc, run.color == CLR_DEFAULT ? TextOn(background)
                                     : run.color == CLR_NONE ? MutedOn(background) : run.color);
                    RECT text{left, top, std::min(left + widths[i], client.right - 8), bottom};
                    DrawTextW(dc, run.text.c_str(), int(run.text.size()), &text,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                    left += widths[i];
                }
            }
        }
        SelectObject(dc, previous);
        DeleteObject(body);
        DeleteObject(strong);
        EndPaint(window, &paint);
        return 0;
    }

    // With the file's colours when the setting is on; if they can't be read, the shape alone.
    static model::Model LoadForPreview(const std::wstring& name, std::span<const char> bytes) {
        if (stl::ReadPreviewColors()) {
            try {
                return model::Load(name, bytes, 0, {}, true);
            } catch (...) {
            }
        }
        return model::Load(name, bytes);
    }

    struct Run { std::wstring text; COLORREF color; bool strong; };

    // "X 60  Y 40  Z 25", plus the unit only when the file states one (3MF), and the part count.
    static std::vector<Run> Caption(const model::Model& model) {
        const auto number = [](double value) {
            wchar_t text[32]{};
            swprintf_s(text, L"%.4g", value);
            return std::wstring(text);
        };
        const auto& mesh = model.mesh;
        std::vector<Run> caption;
        const double dims[3] = {mesh.width, mesh.depth, mesh.height};
        for (int axis = 0; axis < 3; ++axis) {
            const auto* c = render::AxisColors[axis];
            caption.push_back({std::wstring(1, render::AxisNames[axis]),
                               RGB(BYTE(c[0] * 255), BYTE(c[1] * 255), BYTE(c[2] * 255)), true});
            caption.push_back({L" " + number(dims[axis]) + (axis < 2 ? L"   " : L""), CLR_DEFAULT, false});
        }
        // CLR_DEFAULT: main text colour, CLR_NONE: muted, chosen at paint time for the background.
        if (!model.unit.empty()) caption.push_back({model.unit, CLR_NONE, false});
        if (model.parts.size() > 1)
            caption.push_back({L"      " + lang::Text(IDS_PREVIEW_OBJECTS, {std::to_wstring(model.parts.size())}),
                               CLR_NONE, false});
        return caption;
    }

    Input input;
    IUnknown* site{};
    HWND parent{}, window{};
    RECT bounds{};
    stl::Frame frame;
    std::vector<Run> caption;
    std::wstring error;
    COLORREF background = stl::Palette{}.background;   // the frame's background, read at load
};

HBITMAP ThumbnailBitmap(UINT width, UINT height, void** bits) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, bits, nullptr, 0);
}

// Decodes a PNG or JPEG package picture, trims its transparent margins so the model fills the
// thumbnail, and scales it down to `side` (never up).
HRESULT DecodePackagePicture(std::string& encoded, UINT side, HBITMAP* bitmap) {
    if (encoded.empty()) return E_FAIL;
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return hr;
    if (FAILED(hr = factory->CreateStream(&stream)) ||
        FAILED(hr = stream->InitializeFromMemory(reinterpret_cast<BYTE*>(encoded.data()), static_cast<DWORD>(encoded.size()))) ||
        FAILED(hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(hr = decoder->GetFrame(0, &frame))) return hr;

    UINT width{}, height{};
    if (FAILED(hr = frame->GetSize(&width, &height))) return hr;
    if (!width || !height || width > 2048 || height > 2048) return E_FAIL;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(hr = factory->CreateFormatConverter(&converter)) ||
        FAILED(hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return hr;

    // Trim transparent margins: find the opaque content, keep a small border around it.
    std::vector<uint32_t> pixels(size_t(width) * height);
    if (FAILED(hr = converter->CopyPixels(nullptr, width * 4, UINT(pixels.size() * 4),
                                          reinterpret_cast<BYTE*>(pixels.data())))) return hr;
    UINT left = width, top = height, right = 0, bottom = 0;
    for (UINT y = 0; y < height; ++y) {
        const uint32_t* row = pixels.data() + size_t(y) * width;
        for (UINT x = 0; x < width; ++x) {
            if ((row[x] >> 24) <= 16) continue;
            left = std::min(left, x);
            right = std::max(right, x + 1);
            top = std::min(top, y);
            bottom = std::max(bottom, y + 1);
        }
    }
    WICRect crop{0, 0, INT(width), INT(height)};
    if (right > left && bottom > top) {
        const UINT pad = std::max(2u, std::max(right - left, bottom - top) / 25);
        crop.X = INT(left > pad ? left - pad : 0);
        crop.Y = INT(top > pad ? top - pad : 0);
        crop.Width = INT(std::min(width, right + pad)) - crop.X;
        crop.Height = INT(std::min(height, bottom + pad)) - crop.Y;
    }
    IWICBitmapSource* source = converter.Get();
    ComPtr<IWICBitmapClipper> clipper;
    if (crop.Width < INT(width) || crop.Height < INT(height)) {
        if (FAILED(hr = factory->CreateBitmapClipper(&clipper)) || FAILED(hr = clipper->Initialize(source, &crop)))
            return hr;
        source = clipper.Get();
        width = UINT(crop.Width);
        height = UINT(crop.Height);
    }

    ComPtr<IWICBitmapScaler> scaler;
    const UINT edge = std::max(width, height);
    if (edge > side) {
        width = std::max(1u, width * side / edge);
        height = std::max(1u, height * side / edge);
        if (FAILED(hr = factory->CreateBitmapScaler(&scaler)) ||
            FAILED(hr = scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant))) return hr;
        source = scaler.Get();
    }
    void* bits{};
    const auto image = ThumbnailBitmap(width, height, &bits);
    if (!image) return E_OUTOFMEMORY;
    hr = source->CopyPixels(nullptr, width * 4, width * height * 4, static_cast<BYTE*>(bits));
    if (FAILED(hr)) {
        DeleteObject(image);
        return hr;
    }
    *bitmap = image;
    return S_OK;
}

// Transparent, light-blue render of a mesh (STL, OBJ and PLY thumbnails, and 3MF files without a picture).
HRESULT RenderThumbnail(const stl::Mesh& mesh, UINT requested, HBITMAP* bitmap) {
    const int side = static_cast<int>(std::min(requested, MaxRenderSide));
    const auto frame = RenderOverview(mesh, side, 0.94, true);
    void* bits{};
    *bitmap = ThumbnailBitmap(UINT(frame.width), UINT(frame.height), &bits);
    if (!*bitmap) return E_OUTOFMEMORY;
    std::memcpy(bits, frame.pixels.data(), frame.pixels.size() * sizeof(uint32_t));
    return S_OK;
}

class Thumbnail final : public IThumbnailProvider, public IInitializeWithStream, private RefCounted {
public:
    explicit Thumbnail(bool firstPlate) : firstPlate(firstPlate) {}
    IFACEMETHODIMP QueryInterface(REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (id == IID_IUnknown || id == IID_IThumbnailProvider) *output = static_cast<IThumbnailProvider*>(this);
        else if (id == IID_IInitializeWithStream) *output = static_cast<IInitializeWithStream*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return Retain(); }
    IFACEMETHODIMP_(ULONG) Release() override { return Drop(); }
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override { return input.Set(stream); }
    IFACEMETHODIMP GetThumbnail(UINT requested, HBITMAP* bitmap, WTS_ALPHATYPE* alpha) override {
        if (!bitmap || !alpha) return E_POINTER;
        *bitmap = nullptr;
        *alpha = WTSAT_UNKNOWN;
        if (!requested) return E_INVALIDARG;
        try {
            if (firstPlate) {
                if (!input.Get()) return E_UNEXPECTED;
                // The picture the slicer saved (first plate, or the package thumbnail)...
                std::string picture;
                try {
                    picture = model::ReadFirstPlateImage(*input.Get(), std::min(requested, MaxPictureSide));
                } catch (const std::runtime_error&) {
                }
                if (!picture.empty() &&
                    SUCCEEDED(DecodePackagePicture(picture, std::min(requested, MaxPictureSide), bitmap))) {
                    *alpha = WTSAT_ARGB;
                    return S_OK;
                }
                // ...otherwise draw the model itself, as for STL.
                const auto model = model::Load(L"thumbnail.3mf", input.ReadBytes(nullptr), ThumbnailUnpacked);
                if (model.mesh.triangles.empty()) return E_FAIL;
                const auto result = RenderThumbnail(model.mesh, requested, bitmap);
                if (SUCCEEDED(result)) *alpha = WTSAT_ARGB;
                return result;
            }
            // STL, OBJ and PLY: the model itself, in the fixed thumbnail colour (file colours are
            // not loaded). The format comes from the file name, or from the content.
            std::wstring name;
            const auto bytes = input.ReadBytes(&name);
            const auto model = model::Load(name, bytes);
            if (model.mesh.triangles.empty()) return E_FAIL;
            const auto result = RenderThumbnail(model.mesh, requested, bitmap);
            if (SUCCEEDED(result)) *alpha = WTSAT_ARGB;
            return result;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }
private:
    bool firstPlate;
    Input input;
};

class Factory final : public IClassFactory, private RefCounted {
public:
    explicit Factory(REFCLSID clsid) : clsid(clsid) {}
    IFACEMETHODIMP QueryInterface(REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_IClassFactory) return E_NOINTERFACE;
        *output = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return Retain(); }
    IFACEMETHODIMP_(ULONG) Release() override { return Drop(); }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        IUnknown* instance{};
        if (clsid == PreviewClsid) instance = static_cast<IPreviewHandler*>(new (std::nothrow) Preview);
        else instance = static_cast<IThumbnailProvider*>(new (std::nothrow) Thumbnail(clsid == PlateThumbnailClsid));
        if (!instance) return E_OUTOFMEMORY;
        const auto result = instance->QueryInterface(id, output);
        instance->Release();
        return result;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) ++live;
        else --live;
        return S_OK;
    }
private:
    GUID clsid;
};
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID id, void** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    if (clsid != PreviewClsid && clsid != ThumbnailClsid && clsid != PlateThumbnailClsid) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) Factory(clsid);
    if (!factory) return E_OUTOFMEMORY;
    const auto result = factory->QueryInterface(id, output);
    factory->Release();
    return result;
}

STDAPI DllCanUnloadNow() { return live == 0 ? S_OK : S_FALSE; }
