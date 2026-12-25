// virtualdisplay WIDTH HEIGHT — attaches a second display to the agent VM's guest, whose VM has only one, until it
// is killed. Uses CoreGraphics' private CGVirtualDisplay; built on the host and staged by scripts/agent-app.sh.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <sys/sysctl.h>

@interface CGVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(unsigned)w height:(unsigned)h refreshRate:(double)r;
@end

@interface CGVirtualDisplaySettings : NSObject
@property(retain) NSArray* modes;
@property unsigned hiDPI;
@end

@interface CGVirtualDisplayDescriptor : NSObject
@property(retain) dispatch_queue_t queue;
@property(retain) NSString* name;
@property unsigned maxPixelsWide, maxPixelsHigh, productID, vendorID, serialNum;
@property CGSize sizeInMillimeters;
@end

@interface CGVirtualDisplay : NSObject
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor*)d;
- (BOOL)applySettings:(CGVirtualDisplaySettings*)s;
@property(readonly) unsigned displayID;
@end

int main(int argc, char** argv) {
  unsigned w = argc == 3 ? (unsigned)atoi(argv[1]) : 0, h = argc == 3 ? (unsigned)atoi(argv[2]) : 0;
  if (w == 0 || h == 0) { fprintf(stderr, "usage: virtualdisplay WIDTH HEIGHT\n"); return 2; }
  size_t len = sizeof(int);
  int vm = 0;
  if (sysctlbyname("kern.hv_vmm_present", &vm, &len, NULL, 0) != 0 || !vm) {
    fprintf(stderr, "virtualdisplay: runs only inside a VM; on this Mac it would rearrange the user's windows\n");
    return 1;
  }
  CGVirtualDisplayDescriptor* d = [CGVirtualDisplayDescriptor new];
  d.queue = dispatch_get_main_queue();
  d.name = @"External";
  d.maxPixelsWide = w;
  d.maxPixelsHigh = h;
  d.sizeInMillimeters = CGSizeMake(w / 4.0, h / 4.0);
  d.productID = 0x1234;
  d.vendorID = 0x3456;
  d.serialNum = 1;
  CGVirtualDisplay* v = [[CGVirtualDisplay alloc] initWithDescriptor:d];
  CGVirtualDisplaySettings* s = [CGVirtualDisplaySettings new];
  s.modes = @[ [[CGVirtualDisplayMode alloc] initWithWidth:w height:h refreshRate:60] ];
  if (![v applySettings:s]) { fprintf(stderr, "virtualdisplay: the window server refused %ux%u\n", w, h); return 1; }
  dispatch_main();
}
