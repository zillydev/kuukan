// workspace.m — NSWorkspace observers + app-name lookup (ARC).
// Pattern: sketchybar src/workspace.m.
#include "workspace.h"
#include "proc.h"
#import <AppKit/AppKit.h>
#include <errno.h>
#include <signal.h>

static void (*g_space_changed)(void) = NULL;
static void (*g_woke)(void) = NULL;
static void (*g_app_activated)(pid_t) = NULL;
static void (*g_app_terminated)(pid_t) = NULL;
static void (*g_app_hidden)(pid_t) = NULL;

static pid_t running_app_pid(NSRunningApplication* app) {
  if (!app) return 0;
  pid_t pid = app.processIdentifier;
  if (pid <= 0 && app.executableURL) {
    pid_t found = proc_pid_for_executable(app.executableURL.path.fileSystemRepresentation);
    if (found > 0) pid = found;
  }
  return pid > 0 ? pid : 0;
}

@interface SpacesdObserver : NSObject
@end

@implementation SpacesdObserver
- (void)spaceChanged:(NSNotification*)note { if (g_space_changed) g_space_changed(); }
- (void)displayChanged:(NSNotification*)note { if (g_space_changed) g_space_changed(); }
- (void)didWake:(NSNotification*)note { if (g_woke) g_woke(); }
- (void)appActivated:(NSNotification*)note {
  if (!g_app_activated) return;
  pid_t pid = running_app_pid(note.userInfo[NSWorkspaceApplicationKey]);
  if (pid > 0) g_app_activated(pid);
}
- (void)appTerminated:(NSNotification*)note {
  if (!g_app_terminated) return;
  NSRunningApplication* app = note.userInfo[NSWorkspaceApplicationKey];
  if (app && app.processIdentifier > 0) g_app_terminated(app.processIdentifier);
}
- (void)appHidden:(NSNotification*)note {
  if (!g_app_hidden) return;
  pid_t pid = running_app_pid(note.userInfo[NSWorkspaceApplicationKey]);
  if (pid > 0) g_app_hidden(pid);
}
@end

static SpacesdObserver* g_observer = nil;

static void ensure_observer(void) {
  if (!g_observer) {
    NSApplicationLoad();
    g_observer = [SpacesdObserver new];
  }
}

void workspace_observe(void (*space_changed)(void), void (*woke)(void)) {
  // Without NSApplicationLoad, a bare daemon's runloop never services AppKit/CGS
  // notification ports (same call as yabai src/yabai.c:139).
  ensure_observer();
  g_space_changed = space_changed;
  g_woke = woke;
  NSNotificationCenter* nc = [[NSWorkspace sharedWorkspace] notificationCenter];
  [nc addObserver:g_observer selector:@selector(spaceChanged:)
             name:NSWorkspaceActiveSpaceDidChangeNotification object:nil];
  [nc addObserver:g_observer selector:@selector(displayChanged:)
             name:@"NSWorkspaceActiveDisplayDidChangeNotification" object:nil];
  [nc addObserver:g_observer selector:@selector(didWake:)
             name:NSWorkspaceDidWakeNotification object:nil];
}

void workspace_observe_apps(void (*app_activated)(pid_t pid),
                            void (*app_terminated)(pid_t pid),
                            void (*app_hidden)(pid_t pid)) {
  ensure_observer();
  g_app_activated = app_activated;
  g_app_terminated = app_terminated;
  g_app_hidden = app_hidden;
  NSNotificationCenter* nc = [[NSWorkspace sharedWorkspace] notificationCenter];
  [nc addObserver:g_observer selector:@selector(appActivated:)
             name:NSWorkspaceDidActivateApplicationNotification object:nil];
  [nc addObserver:g_observer selector:@selector(appTerminated:)
             name:NSWorkspaceDidTerminateApplicationNotification object:nil];
  [nc addObserver:g_observer selector:@selector(appHidden:)
             name:NSWorkspaceDidHideApplicationNotification object:nil];
}

pid_t workspace_frontmost_pid(void) {
  @autoreleasepool {
    NSRunningApplication* app = [[NSWorkspace sharedWorkspace] frontmostApplication];
    if (!app || app.terminated) return 0;
    return running_app_pid(app);
  }
}

bool workspace_app_is_active_alive(pid_t pid) {
  if (pid <= 0) return false;
  if (kill(pid, 0) != 0 && errno == ESRCH) return false;
  @autoreleasepool {
    NSRunningApplication* app =
        [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    if (!app) return false;
    return app.active && !app.terminated && !app.hidden;
  }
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

static void ensure_accessory_policy(void) {
  static bool policy_set = false;
  if (!policy_set) {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    policy_set = true;
  }
}

void* workspace_backdrop_create(uint32_t display_id, uint32_t* out_wid) {
  @autoreleasepool {
    ensure_accessory_policy();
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

#define PIN_BORDER_WIDTH 3.0
#define PIN_BORDER_RADIUS 13.5

static NSColor* color_from_argb_hex(const char* hex) {
  unsigned long v = 0xffcba6f7UL;
  if (hex && strncmp(hex, "0x", 2) == 0 && strlen(hex) == 10)
    v = strtoul(hex + 2, NULL, 16);
  CGFloat a = ((v >> 24) & 0xff) / 255.0;
  CGFloat r = ((v >> 16) & 0xff) / 255.0;
  CGFloat g = ((v >> 8) & 0xff) / 255.0;
  CGFloat b = (v & 0xff) / 255.0;
  return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

static NSRect pin_border_ns_frame(double x, double y, double w, double h) {
  CGRect main_cg = CGDisplayBounds(CGMainDisplayID());
  CGFloat ns_y = main_cg.size.height - (y + h);
  return NSInsetRect(NSMakeRect(x, ns_y, w, h), -PIN_BORDER_WIDTH, -PIN_BORDER_WIDTH);
}

@interface PinBorderView : NSView
@property (nonatomic, strong) NSColor* borderColor;
@end

@implementation PinBorderView
- (BOOL)isOpaque { return NO; }
- (void)drawRect:(NSRect)dirtyRect {
  (void)dirtyRect;
  [[NSColor clearColor] setFill];
  NSRectFill(self.bounds);
  NSRect ring = NSInsetRect(self.bounds, PIN_BORDER_WIDTH / 2.0, PIN_BORDER_WIDTH / 2.0);
  CGFloat rad = MIN(PIN_BORDER_RADIUS, MIN(ring.size.width, ring.size.height) / 2.0);
  NSBezierPath* path = [NSBezierPath bezierPathWithRoundedRect:ring xRadius:rad yRadius:rad];
  path.lineWidth = PIN_BORDER_WIDTH;
  [self.borderColor setStroke];
  [path stroke];
}
@end

@interface PinBorderPanel : NSPanel
@property (nonatomic, strong) PinBorderView* borderView;
@end

@implementation PinBorderPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

void* workspace_pin_border_create(double x, double y, double w, double h, const char* argb_hex) {
  @autoreleasepool {
    ensure_accessory_policy();
    NSRect frame = pin_border_ns_frame(x, y, w, h);
    PinBorderPanel* panel = [[PinBorderPanel alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (!panel) return NULL;
    // Level 3 sits above normal windows while staying below SketchyBar (topmost=window) and menus.
    panel.level = NSFloatingWindowLevel;
    panel.backgroundColor = [NSColor clearColor];
    panel.opaque = NO;
    panel.hasShadow = NO;
    panel.ignoresMouseEvents = YES;
    panel.hidesOnDeactivate = NO;
    panel.releasedWhenClosed = NO;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                             | NSWindowCollectionBehaviorIgnoresCycle
                             | NSWindowCollectionBehaviorTransient;
    PinBorderView* view = [[PinBorderView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    view.borderColor = color_from_argb_hex(argb_hex);
    panel.contentView = view;
    panel.borderView = view;
    [panel setFrame:frame display:YES];
    [panel orderFrontRegardless];
    return (__bridge_retained void*)panel;
  }
}

void workspace_pin_border_update(void* panel_ptr, double x, double y, double w, double h,
                                 bool visible, const char* argb_hex) {
  if (!panel_ptr) return;
  @autoreleasepool {
    PinBorderPanel* panel = (__bridge PinBorderPanel*)panel_ptr;
    if (!visible) {
      if (panel.isVisible) [panel orderOut:nil];
      return;
    }
    NSRect want = pin_border_ns_frame(x, y, w, h);
    if (!NSEqualRects(panel.frame, want))
      [panel setFrame:want display:YES];
    NSColor* col = color_from_argb_hex(argb_hex);
    if (![panel.borderView.borderColor isEqual:col]) {
      panel.borderView.borderColor = col;
      [panel.borderView setNeedsDisplay:YES];
    }
    if (!panel.isVisible) [panel orderFrontRegardless];
  }
}

void workspace_pin_border_destroy(void* panel_ptr) {
  if (!panel_ptr) return;
  @autoreleasepool {
    PinBorderPanel* panel = (__bridge_transfer PinBorderPanel*)panel_ptr;
    [panel orderOut:nil];
    [panel close];
  }
}
