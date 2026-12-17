#include "airside/browser/mocks/platform_authenticator.h"

#import <LocalAuthentication/LocalAuthentication.h>

#include <utility>

#include "base/functional/callback_helpers.h"
#include "device/fido/mac/touch_id_context.h"

namespace airframe::mocks {

bool CanVerifyPasskey() {
  LAContext* context = [[LAContext alloc] init];
  return [context canEvaluatePolicy:LAPolicyDeviceOwnerAuthentication error:nil];
}

base::OnceClosure VerifyPasskey(const std::u16string& reason,
                                base::OnceCallback<void(bool)> reply) {
  // TouchIdContext invalidates the pending LAContext when the request ends.
  auto context = device::fido::mac::TouchIdContext::Create();
  context->PromptTouchId(reason, std::move(reply));
  return base::DoNothingWithBoundArgs(std::move(context));
}

}  // namespace airframe::mocks
