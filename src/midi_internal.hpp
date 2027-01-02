#pragma once
#include <midi.hpp>

#include <vector>


namespace rack {
namespace midi {
namespace internal {


/** Thread-local delivery filter used by context-scoped input drivers
(keyboard/mouse/gamepad) while invoking InputDevice::onMessage().
When active, only Inputs belonging to targetContext receive the message.
*/
struct DeliveryContextScope {
	bool previousActive;
	Context* previousTarget;

	explicit DeliveryContextScope(Context* target);
	~DeliveryContextScope();

	DeliveryContextScope(const DeliveryContextScope&) = delete;
	DeliveryContextScope& operator=(const DeliveryContextScope&) = delete;
};


bool hasAnySubscribedInput(InputDevice* device);
bool hasSubscribedInputForContext(InputDevice* device, Context* context);


} // namespace internal
} // namespace midi
} // namespace rack
