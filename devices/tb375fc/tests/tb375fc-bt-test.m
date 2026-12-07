/* TB375FC CoreBluetooth & BluetoothManager live probe.
 * Adapted from work/references/hakios-xnu-mtk-new origin/mtk:userland/src/bt_test.m.
 * Usage: tb375fc-bt-test [SECONDS]
 */
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <stdio.h>
#include <stdlib.h>

extern mach_port_t bootstrap_port;
extern kern_return_t bootstrap_look_up(mach_port_t, const char *, mach_port_t *);

@interface TBScanner : NSObject <CBCentralManagerDelegate>
@property (nonatomic) unsigned seen;
@property (nonatomic) NSInteger lastState;
@end

@implementation TBScanner
- (void)centralManagerDidUpdateState:(CBCentralManager *)central
{
    self.lastState = central.state;
    printf("bt-test: CBCentralManager state=%ld (5=PoweredOn)\n", (long)central.state);
    if (central.state == CBManagerStatePoweredOn) {
        [central scanForPeripheralsWithServices:nil options:@{ CBCentralManagerScanOptionAllowDuplicatesKey : @NO }];
        printf("bt-test: CoreBluetooth BLE scan started\n");
    }
    fflush(stdout);
}

- (void)centralManager:(CBCentralManager *)central didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData RSSI:(NSNumber *)RSSI
{
    self.seen++;
    if (self.seen <= 15) {
        NSString *adv = [[advertisementData description] stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
        printf("bt-test: #%u uuid=%s name=%s rssi=%d adv=%s\n",
            self.seen, peripheral.identifier.UUIDString.UTF8String,
            peripheral.name ? peripheral.name.UTF8String : "-", RSSI.intValue, adv.UTF8String);
        fflush(stdout);
    }
}
@end

int
main(int argc, char **argv)
{
    @autoreleasepool {
        double seconds = argc > 1 ? atof(argv[1]) : 8.0;
        if (seconds < 2.0) seconds = 2.0;
        if (seconds > 30.0) seconds = 30.0;

        typedef bool (*mg_bool_fn)(CFStringRef);
        mg_bool_fn mg = (mg_bool_fn)dlsym(RTLD_DEFAULT, "MGGetBoolAnswer");
        for (NSString *k in @[ @"bluetooth", @"BluetoothCapability", @"wifi" ]) {
            printf("bt-test: MG %s=%d\n", k.UTF8String, mg ? (int)mg((__bridge CFStringRef)k) : -1);
        }
        for (NSString *svc in @[ @"com.apple.bluetooth.xpc", @"com.apple.server.bluetooth.general.xpc",
                                 @"com.apple.server.bluetooth", @"com.apple.BlueTool" ]) {
            mach_port_t p = MACH_PORT_NULL;
            kern_return_t kr = bootstrap_look_up(bootstrap_port, svc.UTF8String, &p);
            printf("bt-test: lookup %s -> %d\n", svc.UTF8String, kr);
        }

        void *h = dlopen("/System/Library/PrivateFrameworks/BluetoothManager.framework/BluetoothManager", RTLD_NOW);
        Class bmCls = NSClassFromString(@"BluetoothManager");
        id bm = bmCls ? [bmCls performSelector:NSSelectorFromString(@"sharedInstance")] : nil;
        printf("bt-test: BluetoothManager dlopen=%p instance=%p\n", h, (__bridge void *)bm);
        if (bm) {
            BOOL avail = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"available"));
            BOOL enabled = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"enabled"));
            BOOL powered = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"powered"));
            printf("bt-test: BluetoothManager available=%d enabled=%d powered=%d\n", avail, enabled, powered);
            if (!enabled) {
                ((BOOL (*)(id, SEL, BOOL))objc_msgSend)(bm, NSSelectorFromString(@"setEnabled:"), YES);
                ((BOOL (*)(id, SEL, BOOL))objc_msgSend)(bm, NSSelectorFromString(@"setPowered:"), YES);
                printf("bt-test: requested BluetoothManager setEnabled:YES setPowered:YES\n");
            }
        }
        fflush(stdout);

        TBScanner *scanner = [TBScanner new];
        CBCentralManager *cm = [[CBCentralManager alloc] initWithDelegate:scanner queue:dispatch_get_main_queue()];
        printf("bt-test: initial CBManager auth=%ld state=%ld\n", (long)CBManager.authorization, (long)cm.state);
        fflush(stdout);

        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
        printf("bt-test: done seconds=%.1f final_state=%ld discovered=%u\n",
            seconds, (long)scanner.lastState, scanner.seen);
        if (bm) {
            BOOL avail = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"available"));
            BOOL enabled = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"enabled"));
            BOOL powered = ((BOOL (*)(id, SEL))objc_msgSend)(bm, NSSelectorFromString(@"powered"));
            printf("bt-test: final BluetoothManager available=%d enabled=%d powered=%d\n", avail, enabled, powered);
        }
        fflush(stdout);
        return scanner.lastState == CBManagerStatePoweredOn ? 0 : 1;
    }
}
