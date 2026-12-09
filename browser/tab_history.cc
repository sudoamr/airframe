#include "airside/browser/tab_history.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "base/containers/to_vector.h"
#include "base/no_destructor.h"
#include "base/pickle.h"
#include "components/sessions/content/content_serialized_navigation_builder.h"
#include "components/sessions/content/content_serialized_navigation_driver.h"
#include "components/sessions/core/serialized_navigation_entry.h"
#include "components/sessions/core/session_constants.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/session_storage_namespace_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "url/gurl.h"

namespace airframe {

namespace {

// The format of the bytes; a newer one is a new number.
constexpr int kVersion = 1;

// Chrome's SessionCommand limit for one navigation (base_session_service_
// commands.cc): page states over it lose what doesn't fit, as there.
constexpr int kMaxNavigationSize =
    std::numeric_limits<uint16_t>::max() - 1024;

// Chrome's driver (ChromeSerializedNavigationDriver): a restored entry's
// referrer is sanitized for its URL, as Chrome sanitizes it.
class Driver : public sessions::ContentSerializedNavigationDriver {
 public:
  void Sanitize(sessions::SerializedNavigationEntry* navigation) const override {
    content::Referrer old_referrer(
        navigation->referrer_url(),
        content::Referrer::ConvertToPolicy(navigation->referrer_policy()));
    content::Referrer new_referrer = content::Referrer::SanitizeForRequest(
        navigation->virtual_url(), old_referrer);
    if (navigation->referrer_url() != new_referrer.url) {
      navigation->set_referrer_url(GURL());
      navigation->set_referrer_policy(GetDefaultReferrerPolicy());
      navigation->set_encoded_page_state(
          StripReferrerFromPageState(navigation->encoded_page_state()));
    }
  }
};

void UseChromeDriver() {
  static const bool set = [] {
    static base::NoDestructor<Driver> driver;
    sessions::ContentSerializedNavigationDriver::SetInstance(driver.get());
    return true;
  }();
  (void)set;
}

}  // namespace

RestoredHistory::RestoredHistory() = default;
RestoredHistory::RestoredHistory(RestoredHistory&&) = default;
RestoredHistory& RestoredHistory::operator=(RestoredHistory&&) = default;
RestoredHistory::~RestoredHistory() = default;

std::vector<uint8_t> EncodeTabHistory(content::WebContents* contents) {
  UseChromeDriver();
  content::NavigationController& controller = contents->GetController();
  // As SessionServiceBase::BuildCommandsForTab: the current entry (the
  // pending one, if a navigation is under way) and up to
  // gMaxPersistNavigationCount on each side, without the initial entry.
  const int current = controller.GetCurrentEntryIndex();
  const int first =
      std::max(current - sessions::gMaxPersistNavigationCount, 0);
  const int end = std::min(current + sessions::gMaxPersistNavigationCount,
                           controller.GetEntryCount());
  const int pending = controller.GetPendingEntryIndex();
  std::vector<sessions::SerializedNavigationEntry> navigations;
  int selected = 0;
  for (int i = first; i < end; ++i) {
    content::NavigationEntry* entry = i == pending
                                          ? controller.GetPendingEntry()
                                          : controller.GetEntryAtIndex(i);
    if (!entry || entry->IsInitialEntry() ||
        !entry->GetVirtualURL().is_valid()) {
      continue;
    }
    if (i <= current) {
      selected = static_cast<int>(navigations.size());
    }
    navigations.push_back(
        sessions::ContentSerializedNavigationBuilder::FromNavigationEntry(
            i, entry));
  }
  base::Pickle pickle;
  pickle.WriteInt(kVersion);
  pickle.WriteString(
      controller.GetDefaultSessionStorageNamespace()->id());
  pickle.WriteInt(selected);
  pickle.WriteInt(static_cast<int>(navigations.size()));
  for (const sessions::SerializedNavigationEntry& navigation : navigations) {
    navigation.WriteToPickle(kMaxNavigationSize, &pickle);
  }
  return base::ToVector(pickle.AsBytes());
}

std::optional<RestoredHistory> DecodeTabHistory(
    base::span<const uint8_t> bytes,
    content::BrowserContext* context) {
  UseChromeDriver();
  base::Pickle pickle = base::Pickle::WithUnownedBuffer(bytes);
  base::PickleIterator it(pickle);
  int version = 0;
  RestoredHistory restored;
  int count = 0;
  if (!it.ReadInt(&version) || version != kVersion ||
      !it.ReadString(&restored.session_storage_id) ||
      !it.ReadInt(&restored.selected) || !it.ReadInt(&count) || count < 0 ||
      count > 10000) {
    return std::nullopt;
  }
  std::vector<sessions::SerializedNavigationEntry> navigations(
      static_cast<size_t>(count));
  for (sessions::SerializedNavigationEntry& navigation : navigations) {
    if (!navigation.ReadFromPickle(&it)) {
      return std::nullopt;
    }
  }
  restored.selected = std::clamp(restored.selected, 0, std::max(count - 1, 0));
  restored.bytes = base::ToVector(bytes);
  restored.entries =
      sessions::ContentSerializedNavigationBuilder::ToNavigationEntries(
          navigations, context);
  return restored;
}

}  // namespace airframe
