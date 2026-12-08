#ifndef AIRSIDE_BROWSER_MENUS_H_
#define AIRSIDE_BROWSER_MENUS_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "build/build_config.h"
#include "content/public/browser/context_menu_params.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/common/buildflags.h"
#include "ui/gfx/geometry/rect.h"

#if BUILDFLAG(USE_EXTERNAL_POPUP_MENU)
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/choosers/popup_menu.mojom.h"
#endif

namespace content {
class RenderFrameHost;
}  // namespace content

namespace airframe {

class Tab;

// A menu the page opened for a person, held instead of shown (public/
// airframe.h, "Prompts"): a <select>'s list (Mac, where Chrome shows a native
// menu; on Linux the page draws its own, as Chrome's does) or the context
// menu (a right click). A tab has at most one (Tab::menu()); like Chrome's
// native menus it is modal to the tab: a person picks an item or closes it
// before touching the page again.
class Menu {
 public:
  Menu();
  Menu(const Menu&) = delete;
  Menu& operator=(const Menu&) = delete;
  virtual ~Menu();

  // Its id as a prompt (Tab::Prompts).
  int prompt_id() const { return prompt_id_; }
  // "select" or "context_menu".
  virtual std::string kind() const = 0;
  // Its Prompt JSON: id, kind, x, y (where it opens: DIP in the page's
  // view), items [{"type", "label", "enabled", ...}], and the kind's own.
  base::DictValue ToJson() const;
  // Picks item `index` (an enabled option or command). The tab drops the
  // menu.
  virtual void Pick(size_t index) = 0;
  // Closes it without a pick (Esc, a click elsewhere). The tab drops it.
  virtual void Dismiss() = 0;

  // The item a person's answer names ({"index"} or {"label"}), or why
  // there's none.
  base::expected<size_t, std::string> ItemFor(
      const base::DictValue& answer) const;

 protected:
  struct Item {
    std::string type;  // "option", "group", "separator", "command"...
    std::string label;
    bool enabled = false;
    bool checked = false;
    std::string command;  // context menu: what it does
    std::string tool_tip;
  };
  std::vector<Item> items_;
  gfx::Point origin_;  // where it opens
  virtual void AddJson(base::DictValue& json) const {}

 private:
  const int prompt_id_;
};

#if BUILDFLAG(USE_EXTERNAL_POPUP_MENU)
// A <select>'s menu, as Chrome on a Mac gets it (PopupMenuHelper): the
// page's option list, answered through its PopupMenuClient.
class SelectMenu : public Menu {
 public:
  SelectMenu(Tab* tab,
             mojo::PendingRemote<blink::mojom::PopupMenuClient> client,
             const gfx::Rect& bounds,
             double item_font_size,
             int selected_item,
             std::vector<blink::mojom::MenuItemPtr>& items,
             bool right_aligned);
  ~SelectMenu() override;

  std::string kind() const override;
  void Pick(size_t index) override;
  void Dismiss() override;

 private:
  void AddJson(base::DictValue& json) const override;
  void OnGone();

  const raw_ptr<Tab> tab_;
  mojo::Remote<blink::mojom::PopupMenuClient> client_;
  const gfx::Rect bounds_;
  const double font_size_;
  const int selected_;
  const bool right_aligned_;
};
#endif

// The context menu: Chrome's items for what was right-clicked (a link, an
// image, a selection, an editable field, the page), the ones a tab here can
// do.
class ContextMenu : public Menu {
 public:
  ContextMenu(Tab* tab,
              content::RenderFrameHost& frame,
              const content::ContextMenuParams& params);
  ~ContextMenu() override;

  std::string kind() const override;
  void Pick(size_t index) override;
  void Dismiss() override;

 private:
  void AddJson(base::DictValue& json) const override;
  void Add(const char* command, std::string label, bool enabled = true);
  void AddSeparator();
  void Run(const std::string& command);
  // The menu is gone: the page hears it closed (Chrome's
  // NotifyContextMenuClosed), and the tab drops it.
  void Close();

  const raw_ptr<Tab> tab_;
  const content::GlobalRenderFrameHostId frame_;
  const content::ContextMenuParams params_;
  bool closed_ = false;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_MENUS_H_
