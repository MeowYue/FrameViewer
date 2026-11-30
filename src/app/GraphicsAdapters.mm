#include "GraphicsAdapters.h"

#import <Metal/Metal.h>

namespace fv {

AdapterInventory graphicsAdapters() {
    AdapterInventory inventory;
    @autoreleasepool {
        NSArray<id<MTLDevice>> *devices = MTLCopyAllDevices();
        for (id<MTLDevice> device in devices) {
            inventory.adapters.append(GraphicsAdapter{QString::fromNSString(device.name)});
        }
    }
    return inventory;
}

} // namespace fv
