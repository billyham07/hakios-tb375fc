/* TB375FC IOKit "bluetooth" service for iPadOS 16.5 bluetoothd and Settings BluetoothManager.
 *
 * References:
 *   - work/references/hakios-xnu-mtk-new origin/common:drivers/iokit/BoardBluetooth.cpp
 *   - work/references/hakios-xnu-mtk-new origin/mtk:xnu/files/iokit/Kernel/RedwoodBluetooth.cpp
 *
 * bluetoothd looks up IOServiceNameMatching("marconi-bt") then "bluetooth" and reads:
 *   local-mac-address   6 bytes (FindLocalMacAddress)
 *   transport-encoding  uint32 = 3 (H4BC: com.apple.uart.sk.bluetooth + Skywalk kernel pipe)
 *   transport-speed     uint32 = 3000000
 * Settings' BluetoothManager also requires a service named "bluetooth" before BTSessionAttach succeeds.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <sys/errno.h>

extern "C" int tb375fc_bt_publish(const uint8_t mac[6]);
extern "C" void tb375fc_bt_unpublish(void);

class TB375FCBluetooth : public IOService
{
    OSDeclareDefaultStructors(TB375FCBluetooth);
};

OSDefineMetaClassAndStructors(TB375FCBluetooth, IOService);

static TB375FCBluetooth *gTBBluetooth;

int
tb375fc_bt_publish(const uint8_t mac[6])
{
    if (gTBBluetooth != NULL) return 0;
    IOService *platform = IOService::getPlatform();
    TB375FCBluetooth *node = OSTypeAlloc(TB375FCBluetooth);
    if (platform == NULL || node == NULL || !node->init()) {
        OSSafeReleaseNULL(node);
        return ENOMEM;
    }
    uint32_t encoding = 3;       /* H4BC */
    uint32_t speed = 3000000;
    node->setName("bluetooth");
    if (OSData *d = OSData::withBytes(mac, 6)) {
        node->setProperty("local-mac-address", d);
        d->release();
    }
    node->setProperty("transport-encoding", &encoding, sizeof(encoding));
    node->setProperty("transport-speed", &speed, sizeof(speed));
    if (!node->attach(platform)) {
        node->release();
        return ENXIO;
    }
    if (!node->start(platform)) {
        node->detach(platform);
        node->release();
        return ENXIO;
    }
    node->registerService();
    gTBBluetooth = node;
    IOLog("tb375fc-bt: IOKit service \"bluetooth\" registered (mac=%02x:%02x:%02x:%02x:%02x:%02x H4BC)\n",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 0;
}

void
tb375fc_bt_unpublish(void)
{
    if (gTBBluetooth != NULL) {
        gTBBluetooth->terminate(kIOServiceSynchronous);
        OSSafeReleaseNULL(gTBBluetooth);
    }
}
