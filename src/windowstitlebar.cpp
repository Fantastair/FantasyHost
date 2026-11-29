#include "windowstitlebar.h"
#include "theme.h"

#include <sdkddkver.h>
#undef NTDDI_VERSION
#define NTDDI_VERSION NTDDI_WIN10_CO
#include <qt_windows.h>
#include <appmodel.h>
#include <commctrl.h>
#include <roapi.h>
#include <winstring.h>
#include <windowsx.h>

#include <QScopeGuard>

namespace WindowsTitleBarAbi {
// The Windows App SDK is optional at runtime. These WinRT ABI declarations let the
// MinGW build call its windowing APIs without a dependency on C++/WinRT headers.
constexpr GUID appWindowStaticsId{0x3C315C24, 0xD540, 0x5D72, {0xB5, 0x18, 0xB2, 0x26, 0xB8, 0x36, 0x27, 0xCB}};
constexpr GUID titleBarHeightId{0x86FAED38, 0x748A, 0x5B4B, {0x9C, 0xCF, 0x3B, 0xA0, 0x49, 0x6C, 0x90, 0x41}};
constexpr GUID titleBarThemeId{0x07146E74, 0x0410, 0x5597, {0xAB, 0xA7, 0x1A, 0xF2, 0x76, 0xD2, 0xAE, 0x07}};
constexpr GUID colorReferenceId{0xAB8E5D11, 0xB0C1, 0x5A21, {0x95, 0xAE, 0xF1, 0x6B, 0xF3, 0xA3, 0x76, 0x24}};
constexpr GUID inspectableId{0xAF86E2E0, 0xB12D, 0x4C6A, {0x9C, 0x5A, 0xD7, 0xAA, 0x65, 0x10, 0x1E, 0x90}};

struct WindowId { UINT64 value; };
struct PointInt32 { INT32 x, y; };
struct SizeInt32 { INT32 width, height; };
struct RectInt32 { INT32 x, y, width, height; };
struct Color { BYTE alpha, red, green, blue; };

enum class TitleBarHeightOption : INT32 { Tall = 1 };
enum class TitleBarTheme : INT32 { Light = 2, Dark = 3 };

struct AppWindow : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(WindowId *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsShownInSwitchers(bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsShownInSwitchers(bool) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsVisible(bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_OwnerWindowId(WindowId *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Position(PointInt32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Presenter(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(SizeInt32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Title(HSTRING *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Title(HSTRING) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_TitleBar(IInspectable **) = 0;
};

struct AppWindowStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Create(AppWindow **) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateWithPresenter(IInspectable *, AppWindow **) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateWithPresenterAndOwner(IInspectable *, WindowId, AppWindow **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetFromWindowId(WindowId, AppWindow **) = 0;
};

struct AppWindowTitleBar : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_BackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_BackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonBackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonBackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonHoverBackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonHoverBackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonHoverForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonHoverForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonInactiveBackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonInactiveBackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonInactiveForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonInactiveForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonPressedBackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonPressedBackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ButtonPressedForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ButtonPressedForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ExtendsContentIntoTitleBar(bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ExtendsContentIntoTitleBar(bool) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Height(INT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IconShowOptions(INT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IconShowOptions(INT32) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_InactiveBackgroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_InactiveBackgroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_InactiveForegroundColor(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_InactiveForegroundColor(IInspectable *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_LeftInset(INT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_RightInset(INT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetToDefault() = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDragRectangles(UINT32, const RectInt32 *) = 0;
};

struct AppWindowTitleBar2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_PreferredHeightOption(TitleBarHeightOption *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_PreferredHeightOption(TitleBarHeightOption) = 0;
};

struct AppWindowTitleBar3 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_PreferredTheme(TitleBarTheme *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_PreferredTheme(TitleBarTheme) = 0;
};

struct ColorReference : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Value(Color *) = 0;
};
}

using namespace WindowsTitleBarAbi;

namespace {
class TitleBarColor final : public ColorReference {
public:
    explicit TitleBarColor(const QColor &color)
        : value{BYTE(color.alpha()), BYTE(color.red()), BYTE(color.green()), BYTE(color.blue())} {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **result) override
    {
        *result = nullptr;
        if (iid != colorReferenceId && iid != inspectableId && iid != IID_IUnknown)
            return E_NOINTERFACE;
        *result = static_cast<ColorReference *>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&references);
        if (!remaining)
            delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetIids(ULONG *count, IID **ids) override
    {
        *count = 0;
        *ids = static_cast<IID *>(CoTaskMemAlloc(sizeof(IID)));
        if (!*ids)
            return E_OUTOFMEMORY;
        **ids = colorReferenceId;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING *name) override
    {
        constexpr wchar_t className[] = L"Windows.Foundation.IReference`1<Windows.UI.Color>";
        return WindowsCreateString(className, ARRAYSIZE(className) - 1, name);
    }

    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel *level) override
    {
        *level = BaseTrust;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Value(Color *color) override
    {
        *color = value;
        return S_OK;
    }

private:
    const Color value;
    LONG references = 1;
};

class WindowingRuntime {
public:
    using GetWindowId = HRESULT (WINAPI *)(HWND, WindowId *);

    WindowingRuntime()
    {
        const HMODULE kernel = GetModuleHandleW(L"kernelbase.dll");
        const auto create = reinterpret_cast<decltype(&TryCreatePackageDependency)>(
            GetProcAddress(kernel, "TryCreatePackageDependency"));
        const auto add = reinterpret_cast<decltype(&AddPackageDependency)>(
            GetProcAddress(kernel, "AddPackageDependency"));
        remove = reinterpret_cast<decltype(&RemovePackageDependency)>(
            GetProcAddress(kernel, "RemovePackageDependency"));
        if (!create || !add || !remove)
            return;

        for (PCWSTR family : {L"Microsoft.WindowsAppRuntime.2_8wekyb3d8bbwe",
                             L"Microsoft.WindowsAppRuntime.1.8_8wekyb3d8bbwe"}) {
            PWSTR dependency = nullptr;
            if (SUCCEEDED(create(nullptr, family, PACKAGE_VERSION{}, PackageDependencyProcessorArchitectures_None,
                                 PackageDependencyLifetimeKind_Process, nullptr, CreatePackageDependencyOptions_None,
                                 &dependency))) {
                const HRESULT result = add(dependency, PACKAGE_DEPENDENCY_RANK_DEFAULT, AddPackageDependencyOptions_None,
                                           &context, nullptr);
                HeapFree(GetProcessHeap(), 0, dependency);
                if (SUCCEEDED(result))
                    break;
            }
        }
        if (!context)
            return;
        initialized = SUCCEEDED(RoInitialize(RO_INIT_SINGLETHREADED));
        if (!initialized)
            return;
        // This is the entry point used by the SDK's Microsoft.UI.Interop.h wrapper.
        interop = LoadLibraryExW(L"Microsoft.Internal.FrameworkUdk.dll", nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (interop)
            getWindowId = reinterpret_cast<GetWindowId>(GetProcAddress(interop, "Windowing_GetWindowIdFromWindow"));
    }

    ~WindowingRuntime()
    {
        if (initialized)
            RoUninitialize();
        if (interop)
            FreeLibrary(interop);
        if (context)
            remove(context);
    }

    GetWindowId getWindowId = nullptr;

private:
    PACKAGEDEPENDENCY_CONTEXT context = nullptr;
    decltype(&RemovePackageDependency) remove = nullptr;
    HMODULE interop = nullptr;
    bool initialized = false;
};

bool limitWindowRegion(HWND window, LONG width, LONG top, LONG bottom)
{
    RECT region{};
    const RECT target{0, top, width, bottom};
    if (GetWindowRgnBox(window, &region) == SIMPLEREGION && EqualRect(&region, &target))
        return true;

    const HRGN clipping = CreateRectRgn(target.left, target.top, target.right, target.bottom);
    if (!clipping)
        return false;
    if (SetWindowRgn(window, clipping, TRUE))
        return true;
    DeleteObject(clipping);
    return false;
}
}

struct WindowsTitleBar::HeightAdjustment {
    explicit HeightAdjustment(HWND window) : window(window) {}

    ~HeightAdjustment()
    {
        if (captionControls)
            RemoveWindowSubclass(captionControls, captionProc, subclassId);
        if (subclassed)
            RemoveWindowSubclass(window, windowProc, subclassId);
    }

    int apply(int nativeHeight)
    {
        constexpr int preferredHeight = 40; // 60 physical pixels at 150% display scaling.
        const int targetHeight = MulDiv(preferredHeight, GetDpiForWindow(window), USER_DEFAULT_SCREEN_DPI);
        height = 0;
        captionOffset = 0;
        if (targetHeight <= 0 || targetHeight >= nativeHeight || IsIconic(window))
            return nativeHeight;

        // Trim only the visual window. AppWindow owns a separate input region with
        // cutouts for the Qt menu and toolbar.
        const HWND controls = FindWindowExW(window, nullptr, L"ReunionWindowingCaptionControls", nullptr);
        RECT controlsRect{};
        if (!controls || !GetWindowRect(controls, &controlsRect)
            || controlsRect.bottom - controlsRect.top != nativeHeight || controlsRect.right <= controlsRect.left)
            return nativeHeight;

        if (!subclassed) {
            subclassed = SetWindowSubclass(window, windowProc, subclassId, reinterpret_cast<DWORD_PTR>(this));
            if (!subclassed)
                return nativeHeight;
        }
        if (controls != captionControls) {
            if (captionControls)
                RemoveWindowSubclass(captionControls, captionProc, subclassId);
            captionControls = nullptr;
            if (!SetWindowSubclass(controls, captionProc, subclassId, reinterpret_cast<DWORD_PTR>(this)))
                return nativeHeight;
            captionControls = controls;
        }

        const int offset = (nativeHeight - targetHeight) / 2;
        POINT origin{controlsRect.left, controlsRect.top};
        if (!ScreenToClient(window, &origin))
            return nativeHeight;
        captionOffset = offset;
        constexpr UINT moveFlags = SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE;
        if (!limitWindowRegion(controls, controlsRect.right - controlsRect.left, offset, offset + targetHeight)
            || (origin.y != -offset && !SetWindowPos(controls, nullptr, origin.x, -offset, 0, 0, moveFlags))) {
            captionOffset = 0;
            SetWindowRgn(controls, nullptr, TRUE);
            SetWindowPos(controls, nullptr, origin.x, 0, 0, 0, moveFlags);
            return nativeHeight;
        }

        height = targetHeight;
        return height;
    }

private:
    static LRESULT CALLBACK captionProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR id, DWORD_PTR reference)
    {
        auto *layout = reinterpret_cast<HeightAdjustment *>(reference);
        if (message == WM_NCDESTROY) {
            layout->captionControls = nullptr;
            RemoveWindowSubclass(hwnd, captionProc, id);
        }

        const LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        if (message == WM_WINDOWPOSCHANGING && layout->captionOffset > 0) {
            // AppWindow also repositions its controls when the host's z-order changes.
            auto *position = reinterpret_cast<WINDOWPOS *>(lParam);
            if (!(position->flags & SWP_NOMOVE))
                position->y = -layout->captionOffset;
        }
        return result;
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR id, DWORD_PTR reference)
    {
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(hwnd, windowProc, id);

        const LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        if (message == WM_NCHITTEST && (result == HTMINBUTTON || result == HTMAXBUTTON || result == HTCLOSE)) {
            const int limit = reinterpret_cast<HeightAdjustment *>(reference)->height;
            POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (limit > 0 && ScreenToClient(hwnd, &position) && position.y >= limit)
                return HTCLIENT;
        }
        return result;
    }

    static constexpr UINT_PTR subclassId = 1;
    const HWND window;
    HWND captionControls = nullptr;
    int height = 0;
    int captionOffset = 0;
    bool subclassed = false;
};

std::unique_ptr<WindowsTitleBar> WindowsTitleBar::create(WId window)
{
    static const WindowingRuntime runtime;
    WindowId id{};
    if (!runtime.getWindowId || FAILED(runtime.getWindowId(reinterpret_cast<HWND>(window), &id)))
        return {};

    constexpr wchar_t className[] = L"Microsoft.UI.Windowing.AppWindow";
    HSTRING name = nullptr;
    HSTRING_HEADER nameHeader;
    if (FAILED(WindowsCreateStringReference(className, ARRAYSIZE(className) - 1, &nameHeader, &name)))
        return {};
    AppWindowStatics *factory = nullptr;
    if (FAILED(RoGetActivationFactory(name, appWindowStaticsId, reinterpret_cast<void **>(&factory))))
        return {};
    const auto releaseFactory = qScopeGuard([factory] { factory->Release(); });

    AppWindow *appWindow = nullptr;
    if (FAILED(factory->GetFromWindowId(id, &appWindow)) || !appWindow)
        return {};
    const auto releaseWindow = qScopeGuard([appWindow] { appWindow->Release(); });

    IInspectable *titleBar = nullptr;
    if (FAILED(appWindow->get_TitleBar(&titleBar)) || !titleBar)
        return {};
    auto result = std::unique_ptr<WindowsTitleBar>(new WindowsTitleBar(window, titleBar));
    AppWindowTitleBar2 *height = nullptr;
    if (FAILED(titleBar->QueryInterface(titleBarHeightId, reinterpret_cast<void **>(&height))))
        return {};
    const auto releaseHeight = qScopeGuard([height] { height->Release(); });
    auto *bar = static_cast<AppWindowTitleBar *>(titleBar);
    if (FAILED(bar->put_ExtendsContentIntoTitleBar(true)))
        return {};
    if (FAILED(height->put_PreferredHeightOption(TitleBarHeightOption::Tall))) {
        bar->ResetToDefault();
        return {};
    }
    auto *transparent = new TitleBarColor(Qt::transparent);
    bar->put_ButtonBackgroundColor(transparent);
    bar->put_ButtonInactiveBackgroundColor(transparent);
    transparent->Release();
    return result;
}

WindowsTitleBar::WindowsTitleBar(WId window, IInspectable *bar)
    : titleBar(bar), heightAdjustment(std::make_unique<HeightAdjustment>(reinterpret_cast<HWND>(window)))
{
}

WindowsTitleBar::~WindowsTitleBar()
{
    titleBar->Release();
}

WindowsTitleBar::Metrics WindowsTitleBar::updateLayout()
{
    Metrics result{};
    auto *bar = static_cast<AppWindowTitleBar *>(titleBar);
    bar->get_Height(&result.height);
    bar->get_LeftInset(&result.leftInset);
    bar->get_RightInset(&result.rightInset);
    result.height = heightAdjustment->apply(result.height);
    return result;
}

void WindowsTitleBar::setTheme(bool dark)
{
    AppWindowTitleBar3 *theme = nullptr;
    if (SUCCEEDED(titleBar->QueryInterface(titleBarThemeId, reinterpret_cast<void **>(&theme)))) {
        theme->put_PreferredTheme(dark ? TitleBarTheme::Dark : TitleBarTheme::Light);
        theme->Release();
    }
    auto *bar = static_cast<AppWindowTitleBar *>(titleBar);
    const ThemeColors &colors = themeColors(dark);
    auto *hover = new TitleBarColor(colors.hover);
    auto *pressed = new TitleBarColor(colors.selection);
    bar->put_ButtonHoverBackgroundColor(hover);
    bar->put_ButtonPressedBackgroundColor(pressed);
    hover->Release();
    pressed->Release();
}

void WindowsTitleBar::setDragRegions(const QRect &left, const QRect &right)
{
    RectInt32 regions[2];
    UINT32 count = 0;
    for (const QRect &region : {left, right}) {
        if (region.isValid())
            regions[count++] = {region.x(), region.y(), region.width(), region.height()};
    }
    auto *bar = static_cast<AppWindowTitleBar *>(titleBar);
    bar->SetDragRectangles(count, count ? regions : nullptr);
    INT32 nativeHeight = 0;
    if (SUCCEEDED(bar->get_Height(&nativeHeight)))
        heightAdjustment->apply(nativeHeight);
}
