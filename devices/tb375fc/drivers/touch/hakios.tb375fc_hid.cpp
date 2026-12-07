/*
 * TB375FC HID event service for the touch screen (iOS userland: backboardd opens
 * IOService objects with HIDServiceSupport=true through IOHIDEventServiceUserClient
 * type esuc and reads serialized IOHIDEvents from its shared queue).
 *
 * The IOHIDEventService base below is ios-sweet iokit/Kernel/arm/hid/SweetHID.cpp
 * (patch 0058; only the log prefix renamed, and the manufacturer is overridden below); IOHIDEvent, IOHIDEventServiceQueue and
 * IOHIDEventServiceUserClient (hakios.tb375fc_hid{event,queue,uc}.cpp) are its
 * IOHIDFamily-1915.140.3 copies. Headers: drivers/touch/hid/ (iokit/Kernel/tb375fc_hid/).
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <sys/errno.h>
#include <libkern/c++/OSArray.h>
#include <pexpert/pexpert.h>

#include "tb375fc_hid/IOHIDEventService.h"
#include "tb375fc_hid/IOHIDEventServiceUserClient.h"
#include "tb375fc_hid/IOHIDEvent.h"
#include "tb375fc_hid/IOHIDKeys.h"
#include "tb375fc_hid/IOHIDPrivateKeys.h"
#include "tb375fc_hid/IOHIDUsageTables.h"

extern "C" uint64_t mach_absolute_time(void);

/* One open client: the user client and its event callback. */
class IOHIDEventServiceClient : public OSObject {
	OSDeclareDefaultStructors(IOHIDEventServiceClient);
public:
	bool                       initClient() { return OSObject::init(); }
	IOService                 *client;
	void                      *context;
	IOHIDEventService::Action  action;
};
OSDefineMetaClassAndStructors(IOHIDEventServiceClient, OSObject);

#define super IOService
OSDefineMetaClassAndStructors(IOHIDEventService, IOService);

bool
IOHIDEventService::start(IOService *provider)
{
	if (!super::start(provider)) {
		return false;
	}
	_clientLock = IOLockAlloc();
	_clients = OSArray::withCapacity(2);
	_hidWorkLoop = getWorkLoop();
	if (!_clientLock || !_clients || !_hidWorkLoop) {
		return false;
	}
	_hidWorkLoop->retain();
	_hidGate = IOCommandGate::commandGate(this);
	if (!_hidGate || _hidWorkLoop->addEventSource(_hidGate) != kIOReturnSuccess) {
		return false;
	}

	OSString *transport = getTransport();
	OSString *product = getProduct();
	setProperty(kIOHIDTransportKey, transport);
	setProperty(kIOHIDProductKey, product);
	setProperty(kIOHIDManufacturerKey, "Sweet");
	setProperty(kIOHIDVendorIDKey, getVendorID(), 32);
	setProperty(kIOHIDProductIDKey, getProductID(), 32);
	setProperty(kIOHIDLocationIDKey, (unsigned long long)getProductID(), 32);
	setProperty(kIOHIDReportIntervalKey, getReportInterval(), 32);
	setProperty(kIOHIDPrimaryUsagePageKey, getPrimaryUsagePage(), 32);
	setProperty(kIOHIDPrimaryUsageKey, getPrimaryUsage(), 32);
	setProperty(kIOHIDBuiltInKey, kOSBooleanTrue);
	OSSafeReleaseNULL(transport);
	OSSafeReleaseNULL(product);

	OSDictionary *pair = OSDictionary::withCapacity(2);
	OSArray *pairs = OSArray::withCapacity(1);
	OSNumber *page = OSNumber::withNumber(getPrimaryUsagePage(), 32);
	OSNumber *usage = OSNumber::withNumber(getPrimaryUsage(), 32);
	if (pair && pairs && page && usage) {
		pair->setObject(kIOHIDDeviceUsagePageKey, page);
		pair->setObject(kIOHIDDeviceUsageKey, usage);
		pairs->setObject(pair);
		setProperty(kIOHIDDeviceUsagePairsKey, pairs);
	}
	OSSafeReleaseNULL(pair);
	OSSafeReleaseNULL(pairs);
	OSSafeReleaseNULL(page);
	OSSafeReleaseNULL(usage);

	/* What IOHIDFamily's "IOHIDEventServiceUserClient" personality merges in. */
	setProperty("HIDServiceSupport", kOSBooleanTrue);
	setProperty("IOUserClientClass", "IOHIDEventServiceUserClient");
	return true;
}

void
IOHIDEventService::free(void)
{
	if (_hidGate && _hidWorkLoop) {
		_hidWorkLoop->removeEventSource(_hidGate);
	}
	OSSafeReleaseNULL(_hidGate);
	OSSafeReleaseNULL(_hidWorkLoop);
	OSSafeReleaseNULL(_clients);
	if (_clientLock) {
		IOLockFree(_clientLock);
		_clientLock = NULL;
	}
	super::free();
}

bool
IOHIDEventService::open(IOService *client, IOOptionBits options, void *context, Action action)
{
	IOHIDEventServiceClient *data = OSTypeAlloc(IOHIDEventServiceClient);
	bool ok = false;

	if (data && data->initClient()) {
		data->client = client;
		data->context = context;
		data->action = action;
		ok = super::open(client, options, data);
	}
	OSSafeReleaseNULL(data);
	IOLog("tb375fc-hid: %s open by %s -> %d\n", getName(), client ? client->getName() : "?", ok);
	return ok;
}

void
IOHIDEventService::close(IOService *forClient, IOOptionBits options)
{
	super::close(forClient, options);
}

bool
IOHIDEventService::handleOpen(IOService *client, IOOptionBits options __unused, void *argument)
{
	IOHIDEventServiceClient *data = OSDynamicCast(IOHIDEventServiceClient, (OSObject *)argument);
	bool ok = false;

	if (!data) {
		return false;
	}
	IOLockLock(_clientLock);
	if (!handleIsOpenLocked(client)) {
		/* Copy on write: dispatchEvent iterates a snapshot without the lock. */
		OSArray *next = OSArray::withArray(_clients, _clients->getCount() + 1);
		if (next && next->setObject(data)) {
			_clients->release();
			_clients = next;
			ok = true;
		} else {
			OSSafeReleaseNULL(next);
		}
	}
	IOLockUnlock(_clientLock);
	return ok;
}

void
IOHIDEventService::handleClose(IOService *client, IOOptionBits options __unused)
{
	IOLockLock(_clientLock);
	OSArray *next = OSArray::withCapacity(_clients->getCount());
	if (next) {
		for (unsigned int i = 0; i < _clients->getCount(); i++) {
			IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)_clients->getObject(i);
			if (data->client != client) {
				next->setObject(data);
			}
		}
		_clients->release();
		_clients = next;
	}
	IOLockUnlock(_clientLock);
}

bool
IOHIDEventService::handleIsOpenLocked(const IOService *client) const
{
	for (unsigned int i = 0; i < _clients->getCount(); i++) {
		IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)_clients->getObject(i);
		if (client == NULL || data->client == client) {
			return true;
		}
	}
	return false;
}

bool
IOHIDEventService::handleIsOpen(const IOService *client) const
{
	IOLockLock(_clientLock);
	bool open = handleIsOpenLocked(client);
	IOLockUnlock(_clientLock);
	return open;
}

void
IOHIDEventService::dispatchEvent(IOHIDEvent *event, IOOptionBits options)
{
	OSArray *clients;

	event->setSenderID(getRegistryEntryID());
	IOLockLock(_clientLock);
	clients = _clients;
	clients->retain();
	IOLockUnlock(_clientLock);

	for (unsigned int i = 0; i < clients->getCount(); i++) {
		IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)clients->getObject(i);
		if (data->action) {
			(*data->action)(data->client, this, data->context, event, options);
		}
	}
	clients->release();
}

IOHIDEvent *
IOHIDEventService::copyEvent(IOHIDEventType type __unused, IOHIDEvent *matching __unused, IOOptionBits options __unused)
{
	return NULL;
}

IOHIDEvent *
IOHIDEventService::copyMatchingEvent(OSDictionary *matching __unused)
{
	return NULL;
}

IOReturn
IOHIDEventService::setElementValue(UInt32 usagePage __unused, UInt32 usage __unused, UInt32 value __unused)
{
	return kIOReturnUnsupported;
}

IOReturn
IOHIDEventService::setProperties(OSObject *properties)
{
	/* The event system pushes its settings here; nothing to configure. */
	return OSDynamicCast(OSDictionary, properties) ? kIOReturnSuccess : kIOReturnBadArgument;
}

UInt32
IOHIDEventService::getPrimaryUsagePage()
{
	return 0;
}

UInt32
IOHIDEventService::getPrimaryUsage()
{
	return 0;
}

OSString *
IOHIDEventService::getTransport()
{
	return OSString::withCString("SPU");
}

OSString *
IOHIDEventService::getProduct()
{
	return OSString::withCString(getName());
}

UInt32
IOHIDEventService::getVendorID()
{
	return 0x05ac;
}

UInt32
IOHIDEventService::getProductID()
{
	return 0;
}

UInt32
IOHIDEventService::getReportInterval()
{
	return 10000;	/* us */
}

IOReturn
IOHIDEventService::newUserClient(task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler)
{
	IOUserClient *client;

	if (type != kIOHIDEventServiceUserClientType) {
		IOLog("tb375fc-hid: %s user client type 0x%x unsupported\n", getName(), (unsigned)type);
		return super::newUserClient(owningTask, securityID, type, properties, handler);
	}
	client = OSTypeAlloc(IOHIDEventServiceUserClient);
	if (!client) {
		return kIOReturnNoMemory;
	}
	if (!client->initWithTask(owningTask, securityID, type)) {
		client->release();
		IOLog("tb375fc-hid: %s user client init refused\n", getName());
		return kIOReturnBadArgument;
	}
	if (!client->attach(this)) {
		client->release();
		return kIOReturnUnsupported;
	}
	if (!client->start(this)) {
		client->detach(this);
		client->release();
		return kIOReturnUnsupported;
	}
	*handler = client;
	return kIOReturnSuccess;
}


/*
 * TB375FC: the NT36532 touch screen as a built-in, display-integrated digitizer.
 * From ios-sweet SweetHIDTouch (0058, edge bit from 0071) with HelioDarwin 0192's
 * one-collection-per-scan frame(): every hardware frame that changed becomes one
 * collection holding each finger that is down or just lifted. Coordinates are panel
 * pixels (portrait, x 0..1839, y 0..2943) normalized to 0..1.
 */
#define TB_TOUCH_FINGERS 10
#define TB_PANEL_W 1840
#define TB_PANEL_H 2944
#define TB_TOUCH_EDGE_PX 32	/* ~3 mm at this panel's ~0.093 mm pixel pitch */

class TB375FCHIDTouch : public IOHIDEventService {
	OSDeclareDefaultStructors(TB375FCHIDTouch);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	int frame(UInt32 mask, const int *x, const int *y);
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Digitizer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Dig_TouchScreen; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 2; }
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString("TB375FC NT36532"); }
private:
	IOLock *fLock;
	bool fDown[TB_TOUCH_FINGERS];
	bool fEdge[TB_TOUCH_FINGERS];
	IOFixed fX[TB_TOUCH_FINGERS];
	IOFixed fY[TB_TOUCH_FINGERS];
	IOFixed fCentroidX, fCentroidY;
};
OSDefineMetaClassAndStructors(TB375FCHIDTouch, IOHIDEventService);

static TB375FCHIDTouch *gTouch;

bool
TB375FCHIDTouch::start(IOService *provider)
{
	fLock = IOLockAlloc();
	if (!fLock || !IOHIDEventService::start(provider)) {
		return false;
	}
	setProperty(kIOHIDManufacturerKey, "Novatek");
	setProperty("DisplayIntegrated", kOSBooleanTrue);
	/* 12.7-inch 2944x1840 panel: ~171 x 274 mm in the digitizer's portrait axes (16.16). */
	setProperty("SurfaceWidth", (unsigned long long)(171 << 16), 32);
	setProperty("SurfaceHeight", (unsigned long long)(274 << 16), 32);
	gTouch = this;
	registerService();
	IOLog("tb375fc-hid: touch digitizer registered (id 0x%llx)\n", getRegistryEntryID());
	return true;
}

void
TB375FCHIDTouch::free(void)
{
	if (gTouch == this) {
		gTouch = NULL;
	}
	if (fLock) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOHIDEventService::free();
}

int
TB375FCHIDTouch::frame(UInt32 mask, const int *x, const int *y)
{
	if (!x || !y || (mask >> TB_TOUCH_FINGERS)) {
		return EINVAL;
	}
	/* Until a client opens the service the state is kept, so its first frame is complete. */
	IOLockLock(_clientLock);
	bool ready = _clients->getCount() != 0;
	IOLockUnlock(_clientLock);
	if (!ready) {
		return ENXIO;
	}
	IOFixed nextX[TB_TOUCH_FINGERS], nextY[TB_TOUCH_FINGERS];
	bool edge[TB_TOUCH_FINGERS];
	UInt32 changes[TB_TOUCH_FINGERS] = {0};
	UInt32 eventMask = 0;
	IOLockLock(fLock);
	for (unsigned i = 0; i < TB_TOUCH_FINGERS; i++) {
		bool down = (mask & (1u << i)) != 0;
		if (down && (x[i] < 0 || x[i] >= TB_PANEL_W || y[i] < 0 || y[i] >= TB_PANEL_H)) {
			IOLockUnlock(fLock);
			return EINVAL;
		}
		nextX[i] = down ? (IOFixed)(((int64_t)x[i] << 16) / (TB_PANEL_W - 1)) : fX[i];
		nextY[i] = down ? (IOFixed)(((int64_t)y[i] << 16) / (TB_PANEL_H - 1)) : fY[i];
		edge[i] = fEdge[i];
		if (down && !fDown[i]) {
			edge[i] = x[i] < TB_TOUCH_EDGE_PX || x[i] >= TB_PANEL_W - TB_TOUCH_EDGE_PX ||
			    y[i] < TB_TOUCH_EDGE_PX || y[i] >= TB_PANEL_H - TB_TOUCH_EDGE_PX;
			changes[i] |= kIOHIDDigitizerEventIdentity;
		}
		if (down != fDown[i]) {
			changes[i] |= kIOHIDDigitizerEventTouch | kIOHIDDigitizerEventRange;
		}
		if (down && (nextX[i] != fX[i] || nextY[i] != fY[i])) {
			changes[i] |= kIOHIDDigitizerEventPosition;
		}
		eventMask |= changes[i];
	}
	if (!eventMask) {
		IOLockUnlock(fLock);
		return 0;
	}
	uint64_t now = mach_absolute_time();
	IOHIDEvent *collection = IOHIDEvent::digitizerEvent(now, 0,
	    kIOHIDDigitizerTransducerTypeHand, mask != 0, mask ? 1 : 0, 0, 0);
	if (!collection) {
		IOLockUnlock(fLock);
		return ENOMEM;
	}
	collection->setIntegerValue(kIOHIDEventFieldDigitizerCollection, true);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerIsDisplayIntegrated, true);
	collection->setIntegerValue(kIOHIDEventFieldIsBuiltIn, true);
	IOFixed sumX = 0, sumY = 0;
	unsigned contacts = 0, children = 0;
	for (unsigned i = 0; i < TB_TOUCH_FINGERS; i++) {
		bool down = (mask & (1u << i)) != 0;
		if (!down && !fDown[i]) {
			continue;
		}
		IOHIDEvent *child = IOHIDEvent::digitizerEvent(now, i + 1,
		    kIOHIDDigitizerTransducerTypeFinger, down, down ? 1 : 0, nextX[i], nextY[i]);
		if (!child) {
			collection->release();
			IOLockUnlock(fLock);
			return ENOMEM;
		}
		UInt32 childMask = changes[i] | (edge[i] ? kIOHIDDigitizerEventFromEdgeTip : 0);
		child->setIntegerValue(kIOHIDEventFieldDigitizerTouch, down);
		child->setIntegerValue(kIOHIDEventFieldDigitizerIsDisplayIntegrated, true);
		child->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, childMask);
		collection->appendChild(child);
		child->release();
		OSArray *events = collection->getChildren();
		if (!events || events->getCount() != ++children) {
			collection->release();
			IOLockUnlock(fLock);
			return ENOMEM;
		}
		eventMask |= childMask;
		if (down) {
			sumX += nextX[i];
			sumY += nextY[i];
			contacts++;
		}
	}
	if (contacts) {
		fCentroidX = sumX / contacts;
		fCentroidY = sumY / contacts;
	}
	collection->setFixedValue(kIOHIDEventFieldDigitizerX, fCentroidX);
	collection->setFixedValue(kIOHIDEventFieldDigitizerY, fCentroidY);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerTouch, mask != 0);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, eventMask);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerChildEventMask, eventMask);
	for (unsigned i = 0; i < TB_TOUCH_FINGERS; i++) {
		bool down = (mask & (1u << i)) != 0;
		fDown[i] = down;
		fEdge[i] = down && edge[i];
		fX[i] = nextX[i];
		fY[i] = nextY[i];
	}
	IOLockUnlock(fLock);
	dispatchEvent(collection);
	collection->release();
	return 0;
}

/*
 * Boot-arg tbhidtest=1: an in-kernel client opens the digitizer the way
 * IOHIDEventServiceUserClient does (open with an event action) and checks each
 * collection the way the user client hands it on: serialized with readBytes()
 * (what IOHIDEventServiceQueue copies into the shared queue) and parsed back with
 * withBytes() (what the userland event system does). For bring-up without an iOS
 * userland; it is not backboardd.
 */
class TB375FCHIDProbe : public IOService {
	OSDeclareDefaultStructors(TB375FCHIDProbe);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
private:
	static void event(OSObject *target, OSObject *sender, void *context, OSObject *event, IOOptionBits options);
	UInt32 fCount, fBad, fLogged;
	bool fTouch;
};
OSDefineMetaClassAndStructors(TB375FCHIDProbe, IOService);

bool
TB375FCHIDProbe::start(IOService *provider)
{
	TB375FCHIDTouch *touch = OSDynamicCast(TB375FCHIDTouch, provider);
	if (!IOService::start(provider) || !touch) {
		return false;
	}
	return touch->open(this, 0, NULL, &TB375FCHIDProbe::event);
}

void
TB375FCHIDProbe::event(OSObject *target, OSObject *sender __unused, void *context __unused, OSObject *object,
    IOOptionBits options __unused)
{
	TB375FCHIDProbe *self = (TB375FCHIDProbe *)target;
	IOHIDEvent *ev = OSDynamicCast(IOHIDEvent, object);
	bool ok = false;
	size_t len = 0;
	unsigned kids = 0, kidsBack = 0;
	IOFixed bx = 0, by = 0;
	SInt32 touch = 0;

	self->fCount++;
	if (ev) {
		touch = ev->getIntegerValue(kIOHIDEventFieldDigitizerTouch);
		kids = ev->getChildren() ? ev->getChildren()->getCount() : 0;
		len = ev->getLength();
		void *buf = len ? IOMalloc(len) : NULL;
		/* readBytes() returns the payload bytes after the queue header; IOHIDEventServiceQueue ignores it. */
		if (buf && ev->readBytes(buf, len) != 0) {
			IOHIDEvent *back = IOHIDEvent::withBytes(buf, len);
			if (back) {
				kidsBack = back->getChildren() ? back->getChildren()->getCount() : 0;
				bx = back->getFixedValue(kIOHIDEventFieldDigitizerX);
				by = back->getFixedValue(kIOHIDEventFieldDigitizerY);
				ok = back->getType() == kIOHIDEventTypeDigitizer && kidsBack == kids &&
				    bx == ev->getFixedValue(kIOHIDEventFieldDigitizerX) &&
				    by == ev->getFixedValue(kIOHIDEventFieldDigitizerY) &&
				    back->getIntegerValue(kIOHIDEventFieldDigitizerTouch) == touch;
				back->release();
			}
		}
		if (buf) {
			IOFree(buf, len);
		}
	}
	if (!ok) {
		self->fBad++;
	}
	bool edge = (touch != 0) != self->fTouch;
	self->fTouch = touch != 0;
	if ((edge && self->fLogged < 12) || !ok) {
		self->fLogged++;
		IOLog("tb375fc-hid: probe collection %u touch=%d children=%u bytes=%u roundtrip=%s x=%d y=%d\n",
		    self->fCount, (int)touch, kids, (unsigned)len, ok ? "ok" : "BAD",
		    (int)(((int64_t)bx * (TB_PANEL_W - 1)) >> 16), (int)(((int64_t)by * (TB_PANEL_H - 1)) >> 16));
	}
	if (!(self->fCount % 200)) {
		IOLog("tb375fc-hid: probe collections=%u bad=%u\n", self->fCount, self->fBad);
	}
}

/* C entry points for the touch driver (bsd/dev/hakios.tb375fc_touch.c). */
extern "C" int
tb375fc_hid_touch_start(void)
{
	IOService *resources = IOService::getResourceService();
	TB375FCHIDTouch *touch = OSTypeAlloc(TB375FCHIDTouch);
	uint32_t test = 0;

	if (!resources || !touch || !touch->init() || !touch->attach(resources)) {
		OSSafeReleaseNULL(touch);
		IOLog("tb375fc-hid: touch service refused\n");
		return ENOMEM;
	}
	if (!touch->start(resources)) {
		touch->detach(resources);
		touch->release();
		IOLog("tb375fc-hid: touch service start refused\n");
		return ENXIO;
	}
	touch->release();	/* the registry keeps it */
	if (PE_parse_boot_argn("tbhidtest", &test, sizeof(test)) && test) {
		TB375FCHIDProbe *probe = OSTypeAlloc(TB375FCHIDProbe);
		bool ok = probe && probe->init() && probe->attach(touch);
		if (ok && !probe->start(touch)) {
			probe->detach(touch);
			ok = false;
		}
		IOLog("tb375fc-hid: probe client %s\n", ok ? "open" : "refused");
		OSSafeReleaseNULL(probe);
	}
	return 0;
}

extern "C" int
tb375fc_hid_touch_frame(uint32_t mask, const int *x, const int *y)
{
	return gTouch ? gTouch->frame(mask, x, y) : ENXIO;
}
