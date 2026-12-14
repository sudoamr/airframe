#include "airside/browser/tab_window.h"

#include <memory>

#include "base/containers/flat_map.h"
#include "base/containers/flat_set.h"
#include "base/observer_list.h"
#include "base/scoped_observation.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/install.h"
#include "airside/text/buildflags.h"
#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/persona/ablate.h"
#endif
#include "airside/browser/profile.h"
#include "airside/browser/tab.h"
#include "ui/aura/client/default_capture_client.h"
#include "ui/aura/client/focus_change_observer.h"
#include "ui/aura/client/focus_client.h"
#include "ui/aura/window.h"
#include "ui/aura/window_delegate.h"
#include "ui/base/hit_test.h"
#include "ui/compositor/layer_type.h"
#include "ui/aura/window_observer.h"
#include "ui/aura/window_tree_host.h"
#include "ui/display/screen.h"
#include "ui/events/event_source.h"
#include "ui/events/keycodes/dom/dom_keyboard_layout_map.h"
#include "ui/wm/core/default_screen_position_client.h"

namespace airframe {

namespace {

// Chrome's window frame on Linux (its own frame, tab strip and toolbar,
// no bookmarks bar): outerHeight - innerHeight. outerWidth = innerWidth.
// Measured: Google Chrome 158 on Linux (its views UI, run --headless) gives
// outer 780×580, inner 780×493.
constexpr int kChromeTopInset = 87;

// The focus within a tab's window (headless_focus_client.cc).
class FocusClient : public aura::client::FocusClient, public aura::WindowObserver {
 public:
  FocusClient() = default;
  FocusClient(const FocusClient&) = delete;
  FocusClient& operator=(const FocusClient&) = delete;
  ~FocusClient() override = default;

  void AddObserver(aura::client::FocusChangeObserver* observer) override {
    observers_.AddObserver(observer);
  }
  void RemoveObserver(aura::client::FocusChangeObserver* observer) override {
    observers_.RemoveObserver(observer);
  }
  void FocusWindow(aura::Window* window) override {
    if (window && !window->CanFocus()) {
      return;
    }
    observation_.Reset();
    aura::Window* old = focused_;
    focused_ = window;
    if (focused_) {
      observation_.Observe(focused_);
    }
    for (aura::client::FocusChangeObserver& observer : observers_) {
      observer.OnWindowFocused(focused_, old);
    }
    if (auto* observer = aura::client::GetFocusChangeObserver(old)) {
      observer->OnWindowFocused(focused_, old);
    }
    if (auto* observer = aura::client::GetFocusChangeObserver(focused_)) {
      observer->OnWindowFocused(focused_, old);
    }
  }
  void ResetFocusWithinActiveWindow(aura::Window* window) override {
    if (!window->Contains(focused_)) {
      FocusWindow(window);
    }
  }
  aura::Window* GetFocusedWindow() override { return focused_; }

  // aura::WindowObserver:
  void OnWindowDestroying(aura::Window* window) override { FocusWindow(nullptr); }

 private:
  raw_ptr<aura::Window> focused_ = nullptr;
  base::ScopedObservation<aura::Window, aura::WindowObserver> observation_{this};
  base::ObserverList<aura::client::FocusChangeObserver> observers_;
};

// A tab's window on a machine with no display (headless_window_tree_host.cc):
// a compositor and bounds, no platform window. Input reaches it through its
// event sink (native_input_linux.cc).
class WindowTreeHost : public aura::WindowTreeHost {
 public:
  explicit WindowTreeHost(const gfx::Rect& bounds) : bounds_(bounds) {
    CreateCompositor();
    OnAcceleratedWidgetAvailable();
    aura::client::SetFocusClient(window(), &focus_client_);
  }
  WindowTreeHost(const WindowTreeHost&) = delete;
  WindowTreeHost& operator=(const WindowTreeHost&) = delete;
  ~WindowTreeHost() override {
    capture_client_.reset();
    screen_position_client_.reset();
    DestroyCompositor();
    DestroyDispatcher();
  }

  // After InitHost(): the clients that need the root window.
  void InitClients() {
    capture_client_ =
        std::make_unique<aura::client::DefaultCaptureClient>(window());
    // screenX/screenY: the host's place on the screen.
    screen_position_client_ =
        std::make_unique<wm::DefaultScreenPositionClient>(window());
  }

  // aura::WindowTreeHost:
  ui::EventSource* GetEventSource() override { return this; }
  gfx::AcceleratedWidget GetAcceleratedWidget() override {
    return gfx::kNullAcceleratedWidget;
  }
  void ShowImpl() override {}
  void HideImpl() override {}
  gfx::Rect GetBoundsInPixels() const override { return bounds_; }
  void SetBoundsInPixels(const gfx::Rect& bounds) override {
    window()->SetBounds(gfx::Rect(bounds.size()));
    if (bounds_ == bounds) {
      return;
    }
    const bool moved = bounds_.origin() != bounds.origin();
    bounds_ = bounds;
    if (moved) {
      OnHostMovedInPixels();
    }
    OnHostResizedInPixels(bounds.size());
  }
  gfx::Point GetLocationOnScreenInPixels() const override {
    return bounds_.origin();
  }
  void SetCapture() override {}
  void ReleaseCapture() override {}
  bool CaptureSystemKeyEventsImpl(
      std::optional<base::flat_set<ui::DomCode>> codes) override {
    return false;
  }
  void ReleaseSystemKeyEventCapture() override {}
  bool IsKeyLocked(ui::DomCode dom_code) override { return false; }
  // navigator.keyboard.getLayoutMap(): the US layout.
  base::flat_map<std::string, std::string> GetKeyboardLayoutMap() override {
    return ui::GenerateDomKeyboardLayoutMap();
  }
  void SetCursorNative(gfx::NativeCursor cursor) override {}
  void MoveCursorToScreenLocationInPixels(const gfx::Point& location) override {}
  void OnCursorVisibilityChangedNative(bool show) override {}

 private:
  gfx::Rect bounds_;
  FocusClient focus_client_;
  std::unique_ptr<aura::client::DefaultCaptureClient> capture_client_;
  std::unique_ptr<wm::DefaultScreenPositionClient> screen_position_client_;
};

// The window's frame: what Chrome's views widget is to its page. A window
// with a delegate, so the page's top-level window (aura::Window::
// GetToplevelWindow) is the whole window and outerWidth/outerHeight count
// the frame. Draws nothing: there is nobody to see it.
class FrameDelegate : public aura::WindowDelegate {
 public:
  gfx::Size GetMinimumSize() const override { return gfx::Size(); }
  std::optional<gfx::Size> GetMaximumSize() const override { return std::nullopt; }
  void OnBoundsChanged(const gfx::Rect& old_bounds, const gfx::Rect& new_bounds) override {}
  gfx::NativeCursor GetCursor(const gfx::Point& point) override { return gfx::NativeCursor(); }
  int GetNonClientComponent(const gfx::Point& point) const override { return HTCLIENT; }
  bool ShouldDescendIntoChildForEventHandling(aura::Window* child,
                                              const gfx::Point& location) override {
    return true;
  }
  // aura lets a window take focus only if its ancestors can (Window::
  // CanFocus): the page inside must be able to.
  bool CanFocus() override { return true; }
  void OnCaptureLost() override {}
  void OnPaint(const ui::PaintContext& context) override {}
  void OnDeviceScaleFactorChanged(float old_device_scale_factor,
                                  float new_device_scale_factor) override {}
  void OnWindowDestroying(aura::Window* window) override {}
  void OnWindowDestroyed(aura::Window* window) override {}
  void OnWindowTargetVisibilityChanged(bool visible) override {}
  bool HasHitTestMask() const override { return false; }
  void GetHitTestMask(SkPath* mask) const override {}
};

}  // namespace

gfx::Rect WorkArea() {
  return display::Screen::Get()->GetPrimaryDisplay().work_area();
}

// Chrome's WindowSizer::GetDefaultWindowBounds on aura (window_sizer.cc,
// window_sizer_aura.cc): 10 px in from the work area's corner, at most
// 1050 wide, or half the work area on a wide screen.
gfx::Rect ChromeDefaultWindowBounds() {
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  // The Windows persona: Chrome maximized, its window the work area (as
  // measured on Windows 11: outerWidth x outerHeight = availWidth x
  // availHeight at 0,0, the page below the 87 px of tabs and toolbar).
  if (!airside::persona::Off("screen")) {
    return display::Screen::Get()->GetPrimaryDisplay().work_area();
  }
#endif
  constexpr int kWindowTilePixels = 10;
  constexpr int kWindowMaxDefaultWidth = 1050;
  constexpr int kMinScreenWidthForWindowHalving = 1600;
  const display::Display display = display::Screen::Get()->GetPrimaryDisplay();
  const gfx::Rect work_area = display.work_area();
  int width = std::min(work_area.width() - 2 * kWindowTilePixels,
                       kWindowMaxDefaultWidth);
  int height = work_area.height() - 2 * kWindowTilePixels;
  const gfx::Rect screen = display.bounds();
  const double width_to_height =
      static_cast<double>(screen.width()) / screen.height();
  if (width_to_height * 10 >= 16 &&
      work_area.width() > kMinScreenWidthForWindowHalving) {
    width = static_cast<int>(work_area.width() / 2. - 1.5 * kWindowTilePixels);
  }
  if (!display.is_landscape() && height > width) {
    height = (width / 4) * 3;
  }
  return gfx::Rect(kWindowTilePixels + work_area.x(),
                   kWindowTilePixels + work_area.y(), width, height);
}

struct TabWindow::Platform {
  std::unique_ptr<WindowTreeHost> host;
  FrameDelegate frame_delegate;
  std::unique_ptr<aura::Window> frame;  // the page's parent
  gfx::Rect windowed;  // the window's bounds when not fullscreen
  bool fullscreen = false;
};

TabWindow::TabWindow(Tab* tab, const gfx::Rect& web_frame)
    : tab_(tab), platform_(std::make_unique<Platform>()) {
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  // The Windows persona's Chrome is maximized (ChromeDefaultWindowBounds),
  // whatever size the install left its window: a Windows window that isn't
  // has borders this frame doesn't draw.
  const gfx::Rect& install_window =
      !web_frame.IsEmpty() || !airside::persona::Off("screen")
          ? web_frame
          : Profile::FromBrowserContext(tab->contents()->GetBrowserContext())
                ->install()
                .window;
#else
  const gfx::Rect& install_window =
      !web_frame.IsEmpty()
          ? web_frame
          : Profile::FromBrowserContext(tab->contents()->GetBrowserContext())
                ->install()
                .window;
#endif
  platform_->windowed =
      install_window.IsEmpty() ? ChromeDefaultWindowBounds() : install_window;
  // A Wayland session (GNOME's and KDE's default, where Chrome runs natively)
  // gives clients no global coordinates: Chrome's window is at 0,0, so
  // screenX/screenY are 0 (w3c/csswg-drafts#7693).
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  // The Mac persona (task 75): macOS gives windows global coordinates, so
  // the window keeps its place below the menu bar (screenY >= 33): like
  // AppKit's constrainFrameRect, it is moved (or shrunk) into the work area.
  if (airside::persona::Off("screen")) {
    platform_->windowed.set_origin(gfx::Point());
  } else {
    platform_->windowed.AdjustToFit(
        display::Screen::Get()->GetPrimaryDisplay().work_area());
  }
#else
  platform_->windowed.set_origin(gfx::Point());
#endif
  platform_->host = std::make_unique<WindowTreeHost>(platform_->windowed);
  platform_->host->InitHost();
  platform_->host->InitClients();
  platform_->host->window()->Show();
  const gfx::Size size = platform_->windowed.size();
  platform_->frame = std::make_unique<aura::Window>(&platform_->frame_delegate);
  platform_->frame->Init(ui::LAYER_NOT_DRAWN);
  platform_->host->window()->AddChild(platform_->frame.get());
  platform_->frame->SetBounds(gfx::Rect(size));
  platform_->frame->Show();
  aura::Window* page = tab->contents()->GetNativeView();
  platform_->frame->AddChild(page);
  page->SetBounds(gfx::Rect(0, kChromeTopInset, size.width(),
                            std::max(1, size.height() - kChromeTopInset)));
  page->Show();
  platform_->host->Show();
}

TabWindow::~TabWindow() {
  if (aura::Window* page = tab_->contents()->GetNativeView();
      page && page->parent() == platform_->frame.get()) {
    platform_->frame->RemoveChild(page);
  }
  platform_->frame.reset();
  platform_->host.reset();
}

void TabWindow::SetFullscreen(bool fullscreen) {
  platform_->fullscreen = fullscreen;
  aura::Window* page = tab_->contents()->GetNativeView();
  const gfx::Rect bounds =
      fullscreen ? display::Screen::Get()->GetPrimaryDisplay().bounds()
                 : platform_->windowed;
  platform_->host->SetBoundsInPixels(bounds);
  platform_->frame->SetBounds(gfx::Rect(bounds.size()));
  const int inset = fullscreen ? 0 : kChromeTopInset;
  page->SetBounds(gfx::Rect(0, inset, bounds.width(),
                            std::max(1, bounds.height() - inset)));
}

void TabWindow::SetPageSize(const gfx::Size& size) {
  if (platform_->fullscreen) {
    return;
  }
  platform_->windowed.set_size(gfx::Size(size.width(), size.height() + kChromeTopInset));
  platform_->host->SetBoundsInPixels(platform_->windowed);
  platform_->frame->SetBounds(gfx::Rect(platform_->windowed.size()));
  tab_->contents()->GetNativeView()->SetBounds(
      gfx::Rect(0, kChromeTopInset, size.width(), size.height()));
}

gfx::Size TabWindow::page_size() const {
  return tab_->contents()->GetNativeView()->bounds().size();
}

gfx::Rect TabWindow::web_frame() const {
  return platform_->fullscreen
             ? display::Screen::Get()->GetPrimaryDisplay().bounds()
             : platform_->windowed;
}

int TabWindow::web_top_inset() const {
  return platform_->fullscreen ? 0 : kChromeTopInset;
}

void TabWindow::SetWebFrame(const gfx::Rect& frame) {
  // Only the size: on Wayland the window stays at 0,0 (see the constructor).
  if (frame.IsEmpty()) {
    return;
  }
  SetPageSize(gfx::Size(frame.width(),
                        std::max(1, frame.height() - kChromeTopInset)));
}

}  // namespace airframe
