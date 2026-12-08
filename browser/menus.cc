#include "airside/browser/menus.h"

#include <memory>
#include <utility>

#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "components/download/public/common/download_url_parameters.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "content/public/common/url_constants.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/common/context_menu_data/edit_flags.h"
#include "third_party/blink/public/mojom/context_menu/context_menu.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"

namespace airframe {

// ---- Menu ---------------------------------------------------------------

Menu::Menu() : prompt_id_(NextPromptId()) {}
Menu::~Menu() = default;

base::DictValue Menu::ToJson() const {
  base::ListValue items;
  for (const Item& item : items_) {
    base::DictValue d;
    d.Set("type", item.type);
    if (item.type != "separator") {
      d.Set("label", item.label);
      d.Set("enabled", item.enabled);
    }
    if (item.checked) {
      d.Set("checked", true);
    }
    if (!item.command.empty()) {
      d.Set("command", item.command);
    }
    if (!item.tool_tip.empty()) {
      d.Set("tool_tip", item.tool_tip);
    }
    items.Append(std::move(d));
  }
  base::DictValue json;
  json.Set("id", prompt_id_);
  json.Set("kind", kind());
  json.Set("x", origin_.x());
  json.Set("y", origin_.y());
  AddJson(json);
  json.Set("items", std::move(items));
  return json;
}

base::expected<size_t, std::string> Menu::ItemFor(
    const base::DictValue& answer) const {
  auto pickable = [](const Item& item) {
    return item.enabled && item.type != "separator" && item.type != "group";
  };
  if (const base::Value* index = answer.Find("index")) {
    if (!index->is_int() || index->GetInt() < 0 ||
        static_cast<size_t>(index->GetInt()) >= items_.size()) {
      return base::unexpected("index: one of the menu's items (0-" +
                              base::NumberToString(items_.size() - 1) + ")");
    }
    const size_t i = static_cast<size_t>(index->GetInt());
    if (!pickable(items_[i])) {
      return base::unexpected("item " + base::NumberToString(i) +
                              " can't be picked (disabled, a group or a "
                              "separator)");
    }
    return i;
  }
  const std::string* label = answer.FindString("label");
  if (!label) {
    return base::unexpected(
        "pick an item with index or label, or accept: false to close it");
  }
  // The exact label first, then ignoring case and surrounding spaces.
  for (size_t i = 0; i < items_.size(); ++i) {
    if (pickable(items_[i]) && items_[i].label == *label) {
      return i;
    }
  }
  const std::string wanted =
      base::ToLowerASCII(base::TrimWhitespaceASCII(*label, base::TRIM_ALL));
  for (size_t i = 0; i < items_.size(); ++i) {
    if (pickable(items_[i]) &&
        base::ToLowerASCII(base::TrimWhitespaceASCII(
            items_[i].label, base::TRIM_ALL)) == wanted) {
      return i;
    }
  }
  return base::unexpected("no enabled item \"" + *label + "\" in the menu");
}

// ---- SelectMenu ---------------------------------------------------------

#if BUILDFLAG(USE_EXTERNAL_POPUP_MENU)

namespace {

const char* ItemType(blink::mojom::MenuItem::Type type) {
  switch (type) {
    case blink::mojom::MenuItem::Type::kOption:
      return "option";
    case blink::mojom::MenuItem::Type::kCheckableOption:
      return "checkable_option";
    case blink::mojom::MenuItem::Type::kGroup:
      return "group";
    case blink::mojom::MenuItem::Type::kSeparator:
      return "separator";
    case blink::mojom::MenuItem::Type::kSubMenu:
      return "submenu";
  }
  return "option";
}

}  // namespace

SelectMenu::SelectMenu(
    Tab* tab,
    mojo::PendingRemote<blink::mojom::PopupMenuClient> client,
    const gfx::Rect& bounds,
    double item_font_size,
    int selected_item,
    std::vector<blink::mojom::MenuItemPtr>& items,
    bool right_aligned)
    : tab_(tab),
      client_(std::move(client)),
      bounds_(bounds),
      font_size_(item_font_size),
      selected_(selected_item),
      right_aligned_(right_aligned) {
  for (const blink::mojom::MenuItemPtr& item : items) {
    Item i;
    i.type = ItemType(item->type);
    i.label = item->label.value_or(std::string());
    i.enabled = item->enabled;
    i.checked = item->checked;
    i.tool_tip = item->tool_tip.value_or(std::string());
    // Labels as AppKit shows them: Chrome's WebMenuRunner trims nothing,
    // but a group's label is its own disabled row.
    items_.push_back(std::move(i));
  }
  // AppKit puts the menu over the <select>, the chosen item over it.
  origin_ = bounds.origin();
  // The page removed the <select>, or went: the menu closes with it.
  client_.set_disconnect_handler(
      base::BindOnce(&SelectMenu::OnGone, base::Unretained(this)));
}

SelectMenu::~SelectMenu() = default;

std::string SelectMenu::kind() const {
  return "select";
}

void SelectMenu::AddJson(base::DictValue& json) const {
  json.Set("bounds", base::DictValue()
                         .Set("x", bounds_.x())
                         .Set("y", bounds_.y())
                         .Set("width", bounds_.width())
                         .Set("height", bounds_.height()));
  json.Set("selected", selected_);
  json.Set("font_size", font_size_);
  json.Set("right_aligned", right_aligned_);
}

void SelectMenu::Pick(size_t index) {
  if (client_) {
    client_->DidAcceptIndices({static_cast<int32_t>(index)});
  }
  tab_->MenuClosed(this);
}

void SelectMenu::Dismiss() {
  if (client_) {
    client_->DidCancel();
  }
  tab_->MenuClosed(this);
}

void SelectMenu::OnGone() {
  client_.reset();
  tab_->MenuClosed(this);
}

#endif  // BUILDFLAG(USE_EXTERNAL_POPUP_MENU)

// ---- ContextMenu --------------------------------------------------------

namespace {

constexpr net::NetworkTrafficAnnotationTag kSaveAs =
    net::DefineNetworkTrafficAnnotation("airframe_context_menu_save_as", R"(
      semantics {
        sender: "Airframe context menu"
        description: "Saves a link or image a person right-clicked."
        trigger: "Save Link As... or Save Image As... in the context menu."
        data: "None."
        destination: WEBSITE
      }
      policy {
        cookies_allowed: YES
        cookies_store: "user"
        setting: "None."
        policy_exception_justification: "Not implemented."
      })");

}  // namespace

ContextMenu::ContextMenu(Tab* tab,
                         content::RenderFrameHost& frame,
                         const content::ContextMenuParams& params)
    : tab_(tab), frame_(frame.GetGlobalId()), params_(params) {
  origin_ = gfx::Point(params.x, params.y);
  content::WebContents* contents = tab->contents();
  content::NavigationController& nav = contents->GetController();
  const bool has_link = !params.link_url.is_empty();
  const bool has_image =
      params.media_type == blink::mojom::ContextMenuDataMediaType::kImage;
  const bool has_selection = !params.selection_text.empty();
  // Chrome's order (RenderViewContextMenu::InitMenu), with what a tab here
  // can do.
  if (has_link) {
    Add("open_link_in_new_tab", "Open Link in New Tab",
        params.link_url.is_valid());
    Add("open_link_in_new_window", "Open Link in New Window",
        params.link_url.is_valid());
    AddSeparator();
    Add("save_link_as", "Save Link As…", params.link_url.is_valid());
    Add("copy_link_address", "Copy Link Address");
  }
  if (has_image) {
    AddSeparator();
    Add("open_image_in_new_tab", "Open Image in New Tab",
        params.src_url.is_valid());
    Add("save_image_as", "Save Image As…", params.src_url.is_valid());
    Add("copy_image", "Copy Image", params.has_image_contents);
    Add("copy_image_address", "Copy Image Address", params.src_url.is_valid());
  }
  if (params.is_editable) {
    AddSeparator();
    const int flags = params.edit_flags;
    Add("undo", "Undo", flags & blink::ContextMenuDataEditFlags::kCanUndo);
    Add("redo", "Redo", flags & blink::ContextMenuDataEditFlags::kCanRedo);
    AddSeparator();
    Add("cut", "Cut", flags & blink::ContextMenuDataEditFlags::kCanCut);
    Add("copy", "Copy", flags & blink::ContextMenuDataEditFlags::kCanCopy);
    Add("paste", "Paste", flags & blink::ContextMenuDataEditFlags::kCanPaste);
    Add("paste_and_match_style", "Paste and Match Style",
        flags & blink::ContextMenuDataEditFlags::kCanPaste);
    Add("select_all", "Select All",
        flags & blink::ContextMenuDataEditFlags::kCanSelectAll);
  } else if (has_selection) {
    AddSeparator();
    Add("copy", "Copy");
    std::u16string shown = params.selection_text;
    base::TrimWhitespace(shown, base::TRIM_ALL, &shown);
    if (shown.size() > 32) {
      shown = shown.substr(0, 31) + u"…";
    }
    Add("search_web",
        "Search Google for “" + base::UTF16ToUTF8(shown) + "”");
  }
  if (!has_link && !has_image && !has_selection && !params.is_editable) {
    Add("back", "Back", nav.CanGoBack());
    Add("forward", "Forward", nav.CanGoForward());
    Add("reload", "Reload");
    AddSeparator();
    Add("view_page_source", "View Page Source",
        !contents->GetLastCommittedURL().SchemeIs(content::kViewSourceScheme));
  }
  // As Chrome does while its menu is up: a second right click doesn't open
  // another one.
  contents->SetShowingContextMenu(true);
}

ContextMenu::~ContextMenu() {
  Close();
}

std::string ContextMenu::kind() const {
  return "context_menu";
}

void ContextMenu::AddJson(base::DictValue& json) const {
  if (!params_.link_url.is_empty()) {
    json.Set("link_url", params_.link_url.spec());
    json.Set("link_text", base::UTF16ToUTF8(params_.link_text));
  }
  if (!params_.src_url.is_empty()) {
    json.Set("src_url", params_.src_url.spec());
  }
  if (!params_.selection_text.empty()) {
    json.Set("selection_text", base::UTF16ToUTF8(params_.selection_text));
  }
  json.Set("editable", params_.is_editable);
}

void ContextMenu::Add(const char* command, std::string label, bool enabled) {
  Item item;
  item.type = "command";
  item.command = command;
  item.label = std::move(label);
  item.enabled = enabled;
  items_.push_back(std::move(item));
}

void ContextMenu::AddSeparator() {
  if (!items_.empty() && items_.back().type != "separator") {
    Item item;
    item.type = "separator";
    items_.push_back(std::move(item));
  }
}

void ContextMenu::Pick(size_t index) {
  const std::string command = items_[index].command;
  // The page hears the menu closed before the command runs, as in Chrome.
  Close();
  Run(command);
  tab_->MenuClosed(this);
}

void ContextMenu::Dismiss() {
  Close();
  tab_->MenuClosed(this);
}

void ContextMenu::Close() {
  if (closed_) {
    return;
  }
  closed_ = true;
  content::WebContents* contents = tab_->contents();
  contents->SetShowingContextMenu(false);
  contents->NotifyContextMenuClosed(GURL());
}

void ContextMenu::Run(const std::string& command) {
  content::WebContents* contents = tab_->contents();
  content::RenderFrameHost* frame = content::RenderFrameHost::FromID(frame_);
  content::NavigationController& nav = contents->GetController();
  // A new tab, as Chrome's OpenURLWithExtraHeaders: from the page, with its
  // referrer.
  auto open = [&](const GURL& url, WindowOpenDisposition disposition) {
    content::OpenURLParams open(
        url,
        content::Referrer(params_.frame_url.is_valid() ? params_.frame_url
                                                       : params_.page_url,
                          params_.referrer_policy),
        disposition, ui::PAGE_TRANSITION_LINK,
        /*is_renderer_initiated=*/false);
    open.initiator_origin = params_.frame_origin;
    if (frame) {
      open.source_render_frame_id = frame->GetRoutingID();
      open.source_render_process_id = frame->GetProcess()->GetDeprecatedID();
    }
    contents->OpenURL(open, /*navigation_handle_callback=*/{});
  };
  // "Save … As…": a download that asks where to save it (prompt).
  auto save = [&](const GURL& url) {
    if (!frame) {
      return;
    }
    std::unique_ptr<download::DownloadUrlParameters> download =
        frame->CreateDownloadUrlParameters(url, kSaveAs);
    download->set_referrer(params_.frame_url.is_valid() ? params_.frame_url
                                                        : params_.page_url);
    download->set_referrer_policy(
        content::Referrer::ReferrerPolicyForUrlRequest(
            params_.referrer_policy));
    download->set_referrer_encoding(params_.frame_charset);
    download->set_suggested_name(params_.suggested_filename);
    download->set_initiator(params_.frame_origin);
    download->set_prompt(true);
    download->set_download_source(download::DownloadSource::CONTEXT_MENU);
    contents->GetBrowserContext()->GetDownloadManager()->DownloadUrl(
        std::move(download));
  };
  if (command == "open_link_in_new_tab") {
    open(params_.link_url, WindowOpenDisposition::kNewBackgroundTab);
  } else if (command == "open_link_in_new_window") {
    open(params_.link_url, WindowOpenDisposition::kNewWindow);
  } else if (command == "save_link_as") {
    save(params_.link_url);
  } else if (command == "copy_link_address") {
    WriteClipboardText(contents, base::UTF8ToUTF16(params_.link_url.spec()));
  } else if (command == "open_image_in_new_tab") {
    open(params_.src_url, WindowOpenDisposition::kNewBackgroundTab);
  } else if (command == "save_image_as") {
    save(params_.src_url);
  } else if (command == "copy_image") {
    if (frame) {
      frame->CopyImageAt(params_.x, params_.y);
    }
  } else if (command == "copy_image_address") {
    WriteClipboardText(contents, base::UTF8ToUTF16(params_.src_url.spec()));
  } else if (command == "undo") {
    contents->Undo();
  } else if (command == "redo") {
    contents->Redo();
  } else if (command == "cut") {
    contents->Cut();
  } else if (command == "copy") {
    contents->Copy();
  } else if (command == "paste") {
    contents->Paste();
  } else if (command == "paste_and_match_style") {
    contents->PasteAndMatchStyle();
  } else if (command == "select_all") {
    contents->SelectAll();
  } else if (command == "search_web") {
    std::u16string query = params_.selection_text;
    base::TrimWhitespace(query, base::TRIM_ALL, &query);
    open(GURL("https://www.google.com/search?q=" +
              base::EscapeQueryParamValue(base::UTF16ToUTF8(query),
                                          /*use_plus=*/true)),
         WindowOpenDisposition::kNewForegroundTab);
  } else if (command == "back") {
    if (nav.CanGoBack()) {
      nav.GoBack();
    }
  } else if (command == "forward") {
    if (nav.CanGoForward()) {
      nav.GoForward();
    }
  } else if (command == "reload") {
    nav.Reload(content::ReloadType::NORMAL, /*check_for_repost=*/true);
  } else if (command == "view_page_source") {
    open(GURL(std::string(content::kViewSourceScheme) + ":" +
              contents->GetLastCommittedURL().spec()),
         WindowOpenDisposition::kNewForegroundTab);
  }
}

}  // namespace airframe
