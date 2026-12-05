#include "tewaza/browser/application_mac.h"

#include "base/auto_reset.h"
#include "base/check.h"
#include "base/observer_list.h"
#include "content/public/browser/native_event_processor_mac.h"
#include "content/public/browser/native_event_processor_observer_mac.h"

@interface TewazaApplication () <NativeEventProcessor>
@end

@implementation TewazaApplication {
  base::ObserverList<content::NativeEventProcessorObserver>::Unchecked
      _observers;
  BOOL _handlingSendEvent;
}

- (BOOL)isHandlingSendEvent {
  return _handlingSendEvent;
}

- (void)setHandlingSendEvent:(BOOL)handlingSendEvent {
  _handlingSendEvent = handlingSendEvent;
}

- (void)sendEvent:(NSEvent*)event {
  base::AutoReset<BOOL> scoper(&_handlingSendEvent, YES);
  content::ScopedNotifyNativeEventProcessorObserver notifier(&_observers,
                                                             event);
  [super sendEvent:event];
}

- (void)addNativeEventProcessorObserver:
    (content::NativeEventProcessorObserver*)observer {
  _observers.AddObserver(observer);
}

- (void)removeNativeEventProcessorObserver:
    (content::NativeEventProcessorObserver*)observer {
  _observers.RemoveObserver(observer);
}

@end

namespace tewaza {

void RegisterApplication() {
  [TewazaApplication sharedApplication];
  CHECK([NSApp isKindOfClass:[TewazaApplication class]]);
}

}  // namespace tewaza
