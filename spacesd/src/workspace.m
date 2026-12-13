// workspace.m — NSWorkspace observers + app-name lookup (ARC).
// Pattern: sketchybar src/workspace.m.
#include "workspace.h"
#include "proc.h"
#import <AppKit/AppKit.h>

static void (*g_space_changed)(void) = NULL;
static void (*g_woke)(void) = NULL;

@interface SpacesdObserver : NSObject
@end

@implementation SpacesdObserver
- (void)spaceChanged:(NSNotification*)note { if (g_space_changed) g_space_changed(); }
- (void)displayChanged:(NSNotification*)note { if (g_space_changed) g_space_changed(); }
- (void)didWake:(NSNotification*)note { if (g_woke) g_woke(); }
@end

static SpacesdObserver* g_observer = nil;

void workspace_observe(void (*space_changed)(void), void (*woke)(void)) {
  // Without this, a bare daemon's runloop never services the AppKit/CGS
  // notification ports and neither NSWorkspace nor SLSRegisterNotifyProc
  // callbacks are delivered. Same call yabai makes (src/yabai.c:139).
  NSApplicationLoad();
  g_space_changed = space_changed;
  g_woke = woke;
  g_observer = [SpacesdObserver new];
  NSNotificationCenter* nc = [[NSWorkspace sharedWorkspace] notificationCenter];
  [nc addObserver:g_observer selector:@selector(spaceChanged:)
             name:NSWorkspaceActiveSpaceDidChangeNotification object:nil];
  [nc addObserver:g_observer selector:@selector(displayChanged:)
             name:@"NSWorkspaceActiveDisplayDidChangeNotification" object:nil];
  [nc addObserver:g_observer selector:@selector(didWake:)
             name:NSWorkspaceDidWakeNotification object:nil];
}

// Match display name ("Beeper") or bundle name ("Beeper Desktop") — callers
// hold one or the other. nil guards matter: messaging nil returns
// 0 == NSOrderedSame and would match an arbitrary app.
static NSRunningApplication* find_app(const char* name) {
  NSString* want = [NSString stringWithUTF8String:name];
  if (!want) return nil;
  for (NSRunningApplication* app in
       [[NSWorkspace sharedWorkspace] runningApplications]) {
    if (app.activationPolicy != NSApplicationActivationPolicyRegular) continue;
    NSString* ln = app.localizedName;
    NSString* bn = [[app.bundleURL lastPathComponent] stringByDeletingPathExtension];
    if ((ln && [ln caseInsensitiveCompare:want] == NSOrderedSame)
        || (bn && [bn caseInsensitiveCompare:want] == NSOrderedSame))
      return app;
  }
  return nil;
}

bool workspace_activate_app(const char* name) {
  @autoreleasepool {
    NSRunningApplication* app = find_app(name);
    if (!app) return false;
    // LaunchServices activation (open -a semantics: reopen + activate), not
    // -[NSRunningApplication activate]: the latter silently no-ops for PWA
    // and tray-style Electron apps whose window sits on a hidden space.
    if (app.bundleURL) {
      [[NSWorkspace sharedWorkspace]
          openApplicationAtURL:app.bundleURL
                 configuration:[NSWorkspaceOpenConfiguration configuration]
             completionHandler:nil];
      return true;
    }
    return [app activateWithOptions:0]; // options are no-ops on macOS 14+
  }
}



bool workspace_activate_pid(pid_t pid) {
  @autoreleasepool {
    NSRunningApplication* app =
        [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    return app && [app activateWithOptions:0]; // options are no-ops on macOS 14+
  }
}

pid_t workspace_pid_for_app(const char* name) {
  @autoreleasepool {
    NSRunningApplication* app = find_app(name);
    if (!app) return 0;
    pid_t pid = app.processIdentifier;
    // LaunchServices can register a launch without its pid (-1, seen with Discord on macOS 27).
    if (pid <= 0) {
      pid_t found = proc_pid_for_executable(app.executableURL.path.fileSystemRepresentation);
      if (found) pid = found;
    }
    return pid;
  }
}


char* workspace_copy_app_name(pid_t pid) {
  @autoreleasepool {
    NSRunningApplication* app =
        [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    const char* name = [[app localizedName] UTF8String];
    return name ? strdup(name) : NULL;
  }
}

@interface TheaterBackdropPanel : NSPanel
@end

@implementation TheaterBackdropPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
- (void)mouseDown:(NSEvent*)event { (void)event; [self orderBack:nil]; }
- (void)rightMouseDown:(NSEvent*)event { (void)event; [self orderBack:nil]; }
- (void)otherMouseDown:(NSEvent*)event { (void)event; [self orderBack:nil]; }
@end

static NSRect screen_frame_for_display(uint32_t display_id) {
  CGDirectDisplayID did = display_id ? (CGDirectDisplayID)display_id : CGMainDisplayID();
  for (NSScreen* s in [NSScreen screens]) {
    NSNumber* num = [s.deviceDescription objectForKey:@"NSScreenNumber"];
    if (num && [num unsignedIntValue] == did) return s.frame;
  }
  CGRect cg = CGDisplayBounds(did);
  CGRect main_cg = CGDisplayBounds(CGMainDisplayID());
  return NSMakeRect(cg.origin.x,
                    main_cg.size.height - (cg.origin.y + cg.size.height),
                    cg.size.width, cg.size.height);
}

bool workspace_display_bounds(uint32_t display_id, double* x, double* y, double* w, double* h) {
  CGDirectDisplayID did = display_id ? (CGDirectDisplayID)display_id : CGMainDisplayID();
  CGRect r = CGDisplayBounds(did);
  if (r.size.width <= 0 || r.size.height <= 0) return false;
  if (x) *x = r.origin.x;
  if (y) *y = r.origin.y;
  if (w) *w = r.size.width;
  if (h) *h = r.size.height;
  return true;
}

void* workspace_backdrop_create(uint32_t display_id, uint32_t* out_wid) {
  @autoreleasepool {
    static bool policy_set = false;
    if (!policy_set) {
      [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
      policy_set = true;
    }
    NSRect frame = screen_frame_for_display(display_id);
    TheaterBackdropPanel* panel = [[TheaterBackdropPanel alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (!panel) return NULL;
    // Level below normal windows (layer -1) keeps every user window and SketchyBar above the
    // backdrop while still covering wallpaper/desktop icons and staying pinned to a single Space.
    panel.level = NSNormalWindowLevel - 1;
    panel.backgroundColor = [NSColor blackColor];
    panel.opaque = YES;
    panel.alphaValue = 1.0;
    panel.hasShadow = NO;
    panel.ignoresMouseEvents = NO;
    panel.hidesOnDeactivate = NO;
    panel.releasedWhenClosed = NO;
    panel.collectionBehavior = NSWindowCollectionBehaviorIgnoresCycle
                             | NSWindowCollectionBehaviorTransient;
    [panel setFrame:frame display:YES];
    [panel orderBack:nil];
    if (out_wid) *out_wid = (uint32_t)panel.windowNumber;
    return (__bridge_retained void*)panel;
  }
}

void workspace_backdrop_resize(void* panel_ptr, uint32_t display_id) {
  if (!panel_ptr) return;
  @autoreleasepool {
    TheaterBackdropPanel* panel = (__bridge TheaterBackdropPanel*)panel_ptr;
    NSRect want = screen_frame_for_display(display_id);
    if (!NSEqualRects(panel.frame, want))
      [panel setFrame:want display:YES];
  }
}

void workspace_backdrop_destroy(void* panel_ptr) {
  if (!panel_ptr) return;
  @autoreleasepool {
    TheaterBackdropPanel* panel = (__bridge_transfer TheaterBackdropPanel*)panel_ptr;
    [panel orderOut:nil];
    [panel close];
  }
}
