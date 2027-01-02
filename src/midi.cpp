#include <map>
#include <utility>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <tuple>

#include <midi.hpp>
#include "midi_internal.hpp"
#include <string.hpp>
#include <system.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>


namespace rack {
namespace midi {


static std::vector<std::pair<int, Driver*>> drivers;
static std::mutex gSubscriptionsMutex;
static thread_local bool gDeliveryFilterActive = false;
static thread_local Context* gDeliveryFilterContext = NULL;


namespace {


/** Lifetime token pinned while an Input callback is in flight.
Input objects are owned by modules/tests and are not necessarily shared_ptrs,
so destruction waits for active callbacks to finish before the object is freed.
The subscription snapshot only stores raw Input pointers; lookups and
pinning go through this synchronized registry without dereferencing the
pointer, so a concurrent destructor cannot cause a use-after-free.
*/
struct InputLifetime {
	std::mutex mutex;
	std::condition_variable cv;
	bool alive = true;
	int activeCallbacks = 0;
};


static std::mutex gInputLifetimesMutex;
static std::map<Input*, std::shared_ptr<InputLifetime>> gInputLifetimes;


static void registerInputLifetime(Input* input) {
	if (!input)
		return;
	std::lock_guard<std::mutex> lock(gInputLifetimesMutex);
	gInputLifetimes[input] = std::make_shared<InputLifetime>();
}


static void unregisterInputLifetime(Input* input) {
	if (!input)
		return;
	std::shared_ptr<InputLifetime> lifetime;
	{
		std::lock_guard<std::mutex> lock(gInputLifetimesMutex);
		auto it = gInputLifetimes.find(input);
		if (it == gInputLifetimes.end())
			return;
		lifetime = it->second;
		gInputLifetimes.erase(it);
	}
	if (!lifetime)
		return;
	std::unique_lock<std::mutex> lock(lifetime->mutex);
	lifetime->alive = false;
	lifetime->cv.wait(lock, [&lifetime]() {
		return lifetime->activeCallbacks == 0;
	});
}


/** Pins the Input lifetime while reading its fields or invoking a callback.
Returns false if the Input is already being destroyed or was never registered.
*/
static bool pinInput(std::shared_ptr<InputLifetime>* out, Input* input) {
	if (!input || !out)
		return false;
	std::shared_ptr<InputLifetime> lifetime;
	{
		std::lock_guard<std::mutex> lock(gInputLifetimesMutex);
		auto it = gInputLifetimes.find(input);
		if (it == gInputLifetimes.end())
			return false;
		lifetime = it->second;
	}
	if (!lifetime)
		return false;
	{
		std::lock_guard<std::mutex> lock(lifetime->mutex);
		if (!lifetime->alive)
			return false;
		lifetime->activeCallbacks++;
	}
	*out = std::move(lifetime);
	return true;
}


struct PinnedInput {
	std::shared_ptr<InputLifetime> lifetime;

	explicit PinnedInput(std::shared_ptr<InputLifetime> lifetime) : lifetime(std::move(lifetime)) {}

	~PinnedInput() {
		if (!lifetime)
			return;
		std::lock_guard<std::mutex> lock(lifetime->mutex);
		if (lifetime->activeCallbacks > 0)
			lifetime->activeCallbacks--;
		if (lifetime->activeCallbacks == 0)
			lifetime->cv.notify_all();
	}

	PinnedInput(const PinnedInput&) = delete;
	PinnedInput& operator=(const PinnedInput&) = delete;
};


} // namespace


namespace internal {


DeliveryContextScope::DeliveryContextScope(Context* target) {
	previousActive = gDeliveryFilterActive;
	previousTarget = gDeliveryFilterContext;
	gDeliveryFilterActive = true;
	gDeliveryFilterContext = target;
}


DeliveryContextScope::~DeliveryContextScope() {
	gDeliveryFilterActive = previousActive;
	gDeliveryFilterContext = previousTarget;
}


bool hasAnySubscribedInput(InputDevice* device) {
	if (!device)
		return false;
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	return !device->subscribed.empty();
}


bool hasSubscribedInputForContext(InputDevice* device, Context* context) {
	if (!device)
		return false;
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	for (Input* input : device->subscribed) {
		if (!input)
			continue;
		std::shared_ptr<InputLifetime> lifetime;
		if (!pinInput(&lifetime, input))
			continue;
		PinnedInput pinned(std::move(lifetime));
		if (input->context == context)
			return true;
	}
	return false;
}


} // namespace internal


namespace {


/** Restores the calling thread's Context even if a subscriber throws. */
struct ScopedContext {
	Context* previous;

	explicit ScopedContext(Context* context) : previous(contextGet()) {
		contextSet(context);
	}

	~ScopedContext() {
		contextSet(previous);
	}

	ScopedContext(const ScopedContext&) = delete;
	ScopedContext& operator=(const ScopedContext&) = delete;
};


/** Prevents subscriber callbacks from inheriting the input driver's delivery
filter for nested device invocations. Outer callers restore their filter via
DeliveryContextScope. */
struct ScopedFilterPause {
	bool previousActive;
	Context* previousContext;

	ScopedFilterPause() : previousActive(gDeliveryFilterActive), previousContext(gDeliveryFilterContext) {
		gDeliveryFilterActive = false;
		gDeliveryFilterContext = NULL;
	}

	~ScopedFilterPause() {
		gDeliveryFilterActive = previousActive;
		gDeliveryFilterContext = previousContext;
	}

	ScopedFilterPause(const ScopedFilterPause&) = delete;
	ScopedFilterPause& operator=(const ScopedFilterPause&) = delete;
};


} // namespace

std::string Message::toString() const {
	std::string s;
	for (size_t i = 0; i < bytes.size(); i++) {
		if (i > 0)
			s += " ";
		uint8_t b = bytes[i];
		// We could use string::f() here, but use faster method instead.
		// s += string::f("%02x", b);
		uint8_t b1 = (b & 0x0f) >> 0;
		uint8_t b2 = (b & 0xf0) >> 4;
		s += b2 < 0xa ? ('0' + b2) : ('a' + b2 - 0xa);
		s += b1 < 0xa ? ('0' + b1) : ('a' + b1 - 0xa);
	}
	return s;
}


////////////////////
// Device
////////////////////

void InputDevice::subscribe(Input* input) {
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	subscribed.insert(input);
}

void InputDevice::unsubscribe(Input* input) {
	// Remove Input from subscriptions
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	auto it = subscribed.find(input);
	if (it != subscribed.end())
		subscribed.erase(it);
}

void InputDevice::onMessage(const Message& message) {
	// Snapshot subscriptions so callbacks may safely subscribe/unsubscribe.
	// Raw pointers are only looked up in the lifetime registry while pinned;
	// they are never dereferenced unless the Input is still alive.
	std::vector<Input*> inputs;
	bool filterActive = gDeliveryFilterActive;
	Context* filterContext = gDeliveryFilterContext;
	{
		std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
		inputs.assign(subscribed.begin(), subscribed.end());
	}
	ScopedFilterPause filterPause;
	for (Input* input : inputs) {
		if (!input)
			continue;
		std::shared_ptr<InputLifetime> lifetime;
		if (!pinInput(&lifetime, input))
			continue;
		PinnedInput pinned(std::move(lifetime));

		// Safe to read Input fields while the lifetime is pinned.
		Context* context = input->context;
		if (filterActive && context != filterContext)
			continue;
		// Filter channel if message is not a system MIDI message
		if (message.getStatus() != 0xf && input->channel >= 0 && message.getChannel() != input->channel)
			continue;

		// We're probably in the MIDI driver's thread, so set the Rack context
		// for each callback and restore the caller's context afterwards.
		ScopedContext scopedContext(context);

		// Set timestamp to now if unset
		if (message.getFrame() < 0 && context && context->engine) {
			Message msg = message;
			double deltaTime = system::getTime() - context->engine->getBlockTime();
			int64_t deltaFrames = std::floor(deltaTime * context->engine->getSampleRate());
			// Delay message by current Engine block size
			deltaFrames += context->engine->getBlockFrames();
			msg.setFrame(context->engine->getBlockFrame() + deltaFrames);
			// Pass message to Input port
			input->onMessage(msg);
		}
		else {
			// Pass message to Input port
			input->onMessage(message);
		}
	}
}

void OutputDevice::subscribe(Output* output) {
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	subscribed.insert(output);
}

void OutputDevice::unsubscribe(Output* output) {
	std::lock_guard<std::mutex> lock(gSubscriptionsMutex);
	auto it = subscribed.find(output);
	if (it != subscribed.end())
		subscribed.erase(it);
}

////////////////////
// Port
////////////////////

Port::Port() {
	context = contextGet();
}

Port::~Port() {
}

Driver* Port::getDriver() {
	return driver;
}

int Port::getDriverId() {
	return driverId;
}

void Port::setDriverId(int driverId) {
	// Unset device and driver
	setDeviceId(-1);
	driver = NULL;
	this->driverId = -1;

	// Find driver by ID
	driver = midi::getDriver(driverId);
	if (driver) {
		this->driverId = driverId;
	}
	else if (!drivers.empty()) {
		// Set first driver as default
		driver = drivers[0].second;
		this->driverId = drivers[0].first;
	}
	else {
		// No fallback drivers
		return;
	}

	// Set default device if exists
	int defaultDeviceId = getDefaultDeviceId();
	if (defaultDeviceId >= 0)
		setDeviceId(defaultDeviceId);
}

Device* Port::getDevice() {
	return device;
}

int Port::getDeviceId() {
	return deviceId;
}

int Port::getChannel() {
	return channel;
}

void Port::setChannel(int channel) {
	this->channel = channel;
}

std::string Port::getChannelName(int channel) {
	if (channel < 0)
		return string::translate("midi.allChannels");
	else
		return string::f(string::translate("midi.channelNum"), channel + 1);
}

json_t* Port::toJson() {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "driver", json_integer(getDriverId()));

	if (device) {
		std::string deviceName = device->getName();
		if (!deviceName.empty())
			json_object_set_new(rootJ, "deviceName", json_string(deviceName.c_str()));
	}

	json_object_set_new(rootJ, "channel", json_integer(getChannel()));
	return rootJ;
}

void Port::fromJson(json_t* rootJ) {
	setDriverId(-1);

	json_t* driverJ = json_object_get(rootJ, "driver");
	if (driverJ)
		setDriverId(json_integer_value(driverJ));

	if (driver) {
		json_t* deviceNameJ = json_object_get(rootJ, "deviceName");
		if (deviceNameJ) {
			std::string deviceName = json_string_value(deviceNameJ);
			// Search for device ID with equal name
			for (int deviceId : getDeviceIds()) {
				if (getDeviceName(deviceId) == deviceName) {
					setDeviceId(deviceId);
					break;
				}
			}
		}
	}

	json_t* channelJ = json_object_get(rootJ, "channel");
	if (channelJ)
		channel = json_integer_value(channelJ);
}

////////////////////
// Input
////////////////////

Input::Input() {
	reset();
	registerInputLifetime(this);
}

Input::~Input() {
	unregisterInputLifetime(this);
	setDeviceId(-1);
}

void Input::reset() {
	setDriverId(-1);
	channel = -1;
}

std::vector<int> Input::getDeviceIds() {
	if (!driver)
		return {};
	try {
		return driver->getInputDeviceIds();
	}
	catch (Exception& e) {
		WARN("MIDI port could not get input device IDs: %s", e.what());
		return {};
	}
}

int Input::getDefaultDeviceId() {
	if (!driver)
		return -1;
	try {
		return driver->getDefaultInputDeviceId();
	}
	catch (Exception& e) {
		WARN("MIDI port get default input device ID: %s", e.what());
		return -1;
	}
}

void Input::setDeviceId(int deviceId) {
	// Destroy device
	if (driver && this->deviceId >= 0) {
		try {
			driver->unsubscribeInput(this->deviceId, this);
		}
		catch (Exception& e) {
			WARN("MIDI port could not unsubscribe from input: %s", e.what());
		}
	}
	device = inputDevice = NULL;
	this->deviceId = -1;

	// Create device
	if (driver && deviceId >= 0) {
		try {
			device = inputDevice = driver->subscribeInput(deviceId, this);
			if (device) {
				this->deviceId = deviceId;
			}
		}
		catch (Exception& e) {
			WARN("MIDI port could not subscribe to input: %s", e.what());
		}
	}
}

std::string Input::getDeviceName(int deviceId) {
	if (!driver)
		return "";
	try {
		return driver->getInputDeviceName(deviceId);
	}
	catch (Exception& e) {
		WARN("MIDI port could not get input device name: %s", e.what());
		return "";
	}
}

std::vector<int> Input::getChannels() {
	std::vector<int> channels;
	for (int c = -1; c < 16; c++) {
		channels.push_back(c);
	}
	return channels;
}

////////////////////
// InputQueue
////////////////////

struct SeqMessage {
	Message message;
	uint64_t seq;

	/** Returns whether `this` is LATER in time than `other`.
	If frame is same, compares `seq`.
	*/
	bool operator<(const SeqMessage& other) const {
		return std::make_tuple(message.getFrame(), seq) > std::make_tuple(other.message.getFrame(), other.seq);
	}
};

static const size_t InputQueue_maxSize = 8192;

struct InputQueue::Internal {
	std::priority_queue<SeqMessage> queue;
	std::mutex mutex;
	/** Index to preserve ordering for priority_queue since it's unstable.
	*/
	uint64_t nextSeq = 0;
};

InputQueue::InputQueue() {
	internal = new Internal;
}

InputQueue::~InputQueue() {
	// Stop delivery before destroying derived state (internal queue buffer).
	unregisterInputLifetime(this);
	setDeviceId(-1);
	delete internal;
}

void InputQueue::onMessage(const Message& message) {
	std::lock_guard<std::mutex> lock(internal->mutex);
	// Reject MIDI message if queue is full
	if (internal->queue.size() >= InputQueue_maxSize)
		return;
	// Push to queue
	internal->queue.push({message, internal->nextSeq});
	internal->nextSeq++;
}

bool InputQueue::tryPop(Message* messageOut, int64_t maxFrame) {
	std::lock_guard<std::mutex> lock(internal->mutex);

	if (internal->queue.empty())
		return false;

	const SeqMessage& s = internal->queue.top();
	if (s.message.getFrame() <= maxFrame) {
		*messageOut = s.message;
		internal->queue.pop();
		return true;
	}

	return false;
}

size_t InputQueue::size() {
	std::lock_guard<std::mutex> lock(internal->mutex);
	return internal->queue.size();
}


////////////////////
// Output
////////////////////

Output::Output() {
	reset();
}

Output::~Output() {
	setDeviceId(-1);
}

void Output::reset() {
	setDriverId(-1);
	channel = 0;
}

std::vector<int> Output::getDeviceIds() {
	if (!driver)
		return {};
	try {
		return driver->getOutputDeviceIds();
	}
	catch (Exception& e) {
		WARN("MIDI port could not get output device IDs: %s", e.what());
		return {};
	}
}

void Output::setDeviceId(int deviceId) {
	// Destroy device
	if (driver && this->deviceId >= 0) {
		try {
			driver->unsubscribeOutput(this->deviceId, this);
		}
		catch (Exception& e) {
			WARN("MIDI port could not unsubscribe from output: %s", e.what());
		}
	}
	device = outputDevice = NULL;
	this->deviceId = -1;

	// Create device
	if (driver && deviceId >= 0) {
		try {
			device = outputDevice = driver->subscribeOutput(deviceId, this);
			if (device) {
				this->deviceId = deviceId;
			}
		}
		catch (Exception& e) {
			WARN("MIDI port could not subscribe to output: %s", e.what());
		}
	}
}

int Output::getDefaultDeviceId() {
	if (!driver)
		return -1;
	try {
		return driver->getDefaultOutputDeviceId();
	}
	catch (Exception& e) {
		WARN("MIDI port get default output device ID: %s", e.what());
		return -1;
	}
}

std::string Output::getDeviceName(int deviceId) {
	if (!driver)
		return "";
	try {
		return driver->getOutputDeviceName(deviceId);
	}
	catch (Exception& e) {
		WARN("MIDI port could not get output device name: %s", e.what());
		return "";
	}
}

std::vector<int> Output::getChannels() {
	std::vector<int> channels;
	for (int c = 0; c < 16; c++) {
		channels.push_back(c);
	}
	return channels;
}

void Output::sendMessage(const Message& message) {
	if (!outputDevice)
		return;

	// Set channel if message is not a system MIDI message
	Message msg = message;
	if (msg.getStatus() != 0xf && channel >= 0) {
		msg.setChannel(channel);
	}
	// DEBUG("sendMessage %02x %02x %02x", msg.cmd, msg.data1, msg.data2);
	try {
		outputDevice->sendMessage(msg);
	}
	catch (Exception& e) {
		// Don't log error because it could flood the log.
		// WARN("MIDI port could not be sent MIDI message: %s", e.what());
		// TODO Perhaps `setDevice(-1)` if sending message fails?
	}
}


////////////////////
// midi
////////////////////

void init() {
}

void destroy() {
	for (auto& pair : drivers) {
		delete pair.second;
	}
	drivers.clear();
}

void addDriver(int driverId, Driver* driver) {
	assert(driver);
	drivers.push_back(std::make_pair(driverId, driver));
}

std::vector<int> getDriverIds() {
	std::vector<int> driverIds;
	for (auto& pair : drivers) {
		driverIds.push_back(pair.first);
	}
	return driverIds;
}

Driver* getDriver(int driverId) {
	// Search for driver by ID
	for (auto& pair : drivers) {
		if (pair.first == driverId)
			return pair.second;
	}
	return NULL;
}


} // namespace midi
} // namespace rack
