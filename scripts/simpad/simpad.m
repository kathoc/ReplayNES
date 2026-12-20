// simpad: game controller input in a booted iOS simulator through the path Simulator.app uses for a controller
// attached to the Mac (SimulatorKit's IndigoHIDMessageForGameControllerEvent, sent by SimDeviceLegacyHIDClient).
// Unlike GCVirtualController (made inside the app) it arrives as a connected controller ("Gamepad", MFi), as the
// author's 8BitDo / Pro Controller does on the iPad. The message carries the extended gamepad's elements below; the
// tool writes each value into it (the offsets read from SimulatorKit, Xcode 27).
//
// Usage: simpad <udid> <step>...
//   <button>            press and release (0.12 s down, 0.25 s up)
//   <button>:<ms>       press for ms
//   hold:<button>       down (until release:<button>)      release:<button>
//   zl:<v> zr:<v>       a trigger's value 0..1 (stays)
//   ls:<x>,<y> rs:<x>,<y>   a stick's axes -1..1 (stays; ls:0,0 centres it)
//   wait:<ms>           wait
//   buttons: up down left right a b x y l r zl zr
// Build: clang -fobjc-arc -framework Foundation -framework GameController simpad.m -o simpad
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <dlfcn.h>
#import <objc/message.h>

typedef uint8_t *(*MsgFn)(id);
enum { UP, DOWN, LEFT, RIGHT, A, B, X, Y, L, R, ZL, ZR, LX, LY, RX, RY, N };
static double state[N];
static const size_t base = 0x30;  // state[i] at base + 8 i (dpad up .. right stick y)

static int buttonIndex(NSString *s) {
  NSArray *names = @[@"up", @"down", @"left", @"right", @"a", @"b", @"x", @"y", @"l", @"r", @"zl", @"zr"];
  NSUInteger i = [names indexOfObject:s.lowercaseString];
  return i == NSNotFound ? -1 : (int)i;
}

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 3) { fprintf(stderr, "usage: simpad <udid> <step>... (see the source's header)\n"); return 2; }
    NSString *dev = [[NSProcessInfo processInfo].environment[@"DEVELOPER_DIR"] ?: @"/Applications/Xcode.app/Contents/Developer" copy];
    if (!dlopen("/Library/Developer/PrivateFrameworks/CoreSimulator.framework/CoreSimulator", RTLD_NOW)) { fprintf(stderr, "CoreSimulator: %s\n", dlerror()); return 1; }
    NSString *kit = [dev stringByAppendingPathComponent:@"../SharedFrameworks/SimulatorKit.framework/SimulatorKit"];
    void *h = dlopen(kit.fileSystemRepresentation, RTLD_NOW);
    if (!h) { fprintf(stderr, "SimulatorKit: %s\n", dlerror()); return 1; }
    MsgFn make = (MsgFn)dlsym(h, "IndigoHIDMessageForGameControllerEvent");
    if (!make) { fprintf(stderr, "no IndigoHIDMessageForGameControllerEvent\n"); return 1; }

    NSError *err = nil;
    id ctx = ((id(*)(id, SEL, id, NSError **))objc_msgSend)(NSClassFromString(@"SimServiceContext"),
        NSSelectorFromString(@"sharedServiceContextForDeveloperDir:error:"), dev, &err);
    id set = ((id(*)(id, SEL, NSError **))objc_msgSend)(ctx, NSSelectorFromString(@"defaultDeviceSetWithError:"), &err);
    id device = nil;
    for (id d in [set valueForKey:@"devices"]) if ([[[d valueForKey:@"UDID"] UUIDString] isEqualToString:@(argv[1])]) device = d;
    if (!device) { fprintf(stderr, "no simulator %s\n", argv[1]); return 1; }
    id client = ((id(*)(id, SEL, id, NSError **))objc_msgSend)([NSClassFromString(@"_TtC12SimulatorKit24SimDeviceLegacyHIDClient") alloc],
        NSSelectorFromString(@"initWithDevice:error:"), device, &err);
    if (!client) { fprintf(stderr, "HID client: %s\n", err.localizedDescription.UTF8String); return 1; }

    GCExtendedGamepad *g = [GCController controllerWithExtendedGamepad].extendedGamepad;  // the message's header
    dispatch_queue_t q = dispatch_queue_create("simpad", DISPATCH_QUEUE_SERIAL);
    BOOL verbose = getenv("SIMPAD_VERBOSE") != NULL;
    void (^send)(void) = ^{
      uint8_t *m = make(g);
      memcpy(m + base, state, sizeof state);
      if (verbose) { for (int i = 0; i < N; i++) fprintf(stderr, "%g ", ((double *)(m + base))[i]); fprintf(stderr, "\n"); }
      dispatch_semaphore_t s = dispatch_semaphore_create(0);
      ((void(*)(id, SEL, void *, BOOL, id, id))objc_msgSend)(client, NSSelectorFromString(@"sendWithMessage:freeWhenDone:completionQueue:completion:"),
          m, YES, q, ^(NSError *e) { if (e) fprintf(stderr, "send: %s\n", e.localizedDescription.UTF8String); dispatch_semaphore_signal(s); });
      dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
    };
    send();          // the resting state: connects the controller
    usleep(800000);  // the app attaches it before the first press
    for (int i = 2; i < argc; i++) {
      NSString *step = @(argv[i]);
      NSArray<NSString *> *p = [step componentsSeparatedByString:@":"];
      NSString *k = p[0].lowercaseString, *v = p.count > 1 ? p[1] : nil;
      int b = buttonIndex(k);
      if ([k isEqualToString:@"wait"]) { usleep((useconds_t)(v.doubleValue * 1000)); }
      else if (([k isEqualToString:@"zl"] || [k isEqualToString:@"zr"]) && v) { state[b] = v.doubleValue; send(); }
      else if ([k isEqualToString:@"ls"] || [k isEqualToString:@"rs"]) {
        NSArray<NSString *> *xy = [v componentsSeparatedByString:@","];
        if (xy.count != 2) { fprintf(stderr, "%s: ls:<x>,<y>\n", argv[i]); return 2; }
        int ix = [k isEqualToString:@"ls"] ? LX : RX;
        state[ix] = xy[0].doubleValue; state[ix + 1] = xy[1].doubleValue; send();
      }
      else if (([k isEqualToString:@"hold"] || [k isEqualToString:@"release"]) && buttonIndex(v) >= 0) {
        state[buttonIndex(v)] = [k isEqualToString:@"hold"] ? 1 : 0; send();
      }
      else if (b >= 0) {
        state[b] = 1; send(); usleep(v ? (useconds_t)(v.doubleValue * 1000) : 120000);
        state[b] = 0; send(); usleep(250000);
      }
      else { fprintf(stderr, "unknown step %s\n", argv[i]); return 2; }
      printf("%s\n", argv[i]); fflush(stdout);
    }
  }
  return 0;
}
