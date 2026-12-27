/*
 * The pen put at its side of the tablet: Apple's own Pencil pill, shown by SpringBoard. iPadOS's SharingHUDService
 * shows it for a Pencil that accessoryd has identified; this pen is seen by two sensors only, so the same view
 * controller of PencilPairingUI is presented here the way that service does it.
 *
 * com.hakios.pen.dock: state 1 attached, 0 not (posted by the input library in backboardd).
 * com.hakios.pen.battery: state 0 not known, else the percentage + 1 (the pen's own word, over Bluetooth).
 * com.hakios.pen.charge: state 0 not charged, else PEN_CHARGING and the percentage + 1 as the charger has it, if known.
 */
#include <CoreGraphics/CGGeometry.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UI_FRAMEWORK    "/System/Library/PrivateFrameworks/PencilPairingUI.framework/PencilPairingUI"
#define PEN_NAME        "Xiaomi Smart Pen"
#define PEN_CHARGING    0x100
#define PENCIL_2        2
#define BATTERY_SHOWN   2                       /* PNPChargingStatusView's chargingState for a connected Pencil */
#define SHOWN_NS        (4 * NSEC_PER_SEC)      /* Apple's view leaves after 1 s, or never without a battery level */
#define GONE_NS         (6 * NSEC_PER_SEC)      /* whatever happened to the view, the window is not left there */

enum { EDGE_TOP = 1, EDGE_LEFT = 2, EDGE_BOTTOM = 4, EDGE_RIGHT = 8 };
enum { PORTRAIT = 1, UPSIDE_DOWN = 2, HOME_RIGHT = 3, HOME_LEFT = 4 };

static id window, pill;
static unsigned shown;
static unsigned long pill_edge;
static long pill_orientation;
static int battery_token = NOTIFY_TOKEN_INVALID, charge_token = NOTIFY_TOKEN_INVALID;

static void
pen_say(const char *format, ...)
{
	char line[400];
	va_list arguments;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);

	va_start(arguments, format);
	int length = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (fd >= 0) {
		(void)write(fd, line, length < (int)sizeof(line) ? (size_t)length : sizeof(line) - 1);
		close(fd);
	}
}

#define SEND(type, object, name)        ((type (*)(id, SEL))objc_msgSend)((id)(object), sel_registerName(name))
#define SEND1(type, object, name, argument_type, argument) \
	((type (*)(id, SEL, argument_type))objc_msgSend)((id)(object), sel_registerName(name), argument)

static id
string(const char *text)
{
	return SEND1(id, objc_getClass("NSString"), "stringWithUTF8String:", const char *, text);
}

static bool
answers(id object, const char *name)
{
	return object != nil && class_getInstanceMethod(object_getClass(object), sel_registerName(name)) != NULL;
}

/* the sensors are at the right side of the tablet held upright */
static unsigned long
edge_seen(long orientation)
{
	switch (orientation) {
	case UPSIDE_DOWN: return EDGE_LEFT;
	case HOME_RIGHT:  return EDGE_TOP;
	case HOME_LEFT:   return EDGE_BOTTOM;
	default:          return EDGE_RIGHT;
	}
}

static id
main_scene(id application)
{
	id scenes = SEND(id, SEND(id, application, "connectedScenes"), "allObjects"), found = nil;
	id screen = SEND(id, objc_getClass("UIScreen"), "mainScreen");
	Class window_scene = objc_getClass("UIWindowScene");

	for (unsigned long i = 0, n = SEND(unsigned long, scenes, "count"); i < n; i++) {
		id scene = SEND1(id, scenes, "objectAtIndex:", unsigned long, i);
		if (SEND1(BOOL, scene, "isKindOfClass:", Class, window_scene) && SEND(id, scene, "screen") == screen) {
			if (strstr(class_getName(object_getClass(scene)), "SBWindowScene") != NULL) {
				return scene;
			}
			found = found != nil ? found : scene;
		}
	}
	return found;
}

static void
put_away(void)
{
	if (window != nil) {
		SEND1(void, window, "setHidden:", BOOL, YES);
		SEND1(void, window, "setRootViewController:", id, nil);
		SEND(void, window, "release");
		SEND(void, pill, "release");
		window = pill = nil;
	}
}

static void
leave(void)
{
	if (window != nil) {
		id root = SEND(id, window, "rootViewController");
		if (SEND(id, root, "presentedViewController") != nil) {
			((void (*)(id, SEL, BOOL, id))objc_msgSend)(root, sel_registerName("dismissViewControllerAnimated:completion:"),
			    YES, nil);
		}
	}
}

static uint64_t
battery_now(void)
{
	static uint64_t exact;          /* the charger's last word */
	uint64_t battery = 0, charge = 0;

	notify_get_state(battery_token, &battery);
	notify_get_state(charge_token, &charge);
	if ((charge & 0xff) != 0) {
		return exact = charge & 0xff, charge;
	}
	/* the pen itself says 70 from 70 to 79 */
	if (exact != 0 && (battery == 0 || (battery <= exact && exact < battery + 10))) {
		battery = exact;
	}
	return battery | (charge & PEN_CHARGING);
}

static id
state_of_pen(unsigned long edge, long orientation, uint64_t battery)
{
	id state = SEND(id, SEND(id, SEND(id, objc_getClass("PNPDeviceState"), "alloc"), "init"), "autorelease");

	long percent = (long)(battery & 0xff) - 1;
	SEND1(void, state, "setName:", id, string(PEN_NAME));
	SEND1(void, state, "setDisplayName:", id, string(PEN_NAME));
	SEND1(void, state, "setIdentifier:", id, SEND(id, objc_getClass("NSUUID"), "UUID"));
	SEND1(void, state, "setDeviceType:", long, PENCIL_2);
	SEND1(void, state, "setEdge:", unsigned long, edge);
	SEND1(void, state, "setOrientation:", unsigned long, (unsigned long)orientation);
	SEND1(void, state, "setBatteryLevelUnknown:", BOOL, percent < 0);
	SEND1(void, state, "setBatteryLevel:", double, percent < 0 ? 0 : percent / 100.0);
	SEND1(void, state, "setIsCharging:", BOOL, (battery & PEN_CHARGING) != 0);
	return state;
}

/*
 * The level goes to the view itself: given to its controller, it starts the timer that closes the pill after 1 s.
 * The view shows the level only when it is told that the pen is connected, which its controller never does.
 */
static void
show_battery(void)
{
	uint64_t battery = battery_now();

	if (pill == nil || (battery & 0xff) == 0) {
		return;
	}
	/* the controller's own view is only the container of the pill */
	Ivar inside = class_getInstanceVariable(object_getClass(pill), "_chargingStatusView");
	id view = inside != NULL ? object_getIvar(pill, inside) : nil;
	if (answers(view, "updateChargingState:") && answers(view, "setShowsCharging:")) {
		SEND1(void, view, "setDeviceState:", id, state_of_pen(pill_edge, pill_orientation, battery));
		SEND1(void, view, "updateChargingState:", long, BATTERY_SHOWN);
		SEND1(void, view, "setShowsCharging:", BOOL, YES);
		pen_say("hakios: pen: battery %d%s\n", (int)(battery & 0xff) - 1,
		    (battery & PEN_CHARGING) != 0 ? ", charging" : "");
	} else {
		pen_say("hakios: pen: no place for the battery level, view %p\n", (void *)view);
	}
}

static void
show(void)
{
	id application = SEND(id, objc_getClass("UIApplication"), "sharedApplication");
	id scene = main_scene(application);
	long orientation = answers(application, "activeInterfaceOrientation") ?
	    SEND(long, application, "activeInterfaceOrientation") : PORTRAIT;
	double *level = dlsym(RTLD_DEFAULT, "UIScreenshotServicesWindowLevel");
	unsigned mine = ++shown;

	if (dlopen(UI_FRAMEWORK, RTLD_LAZY) == NULL || objc_getClass("PNPChargingStatusViewController") == nil || scene == nil) {
		pen_say("hakios: pen: no pill, scene %p: %s\n", (void *)scene, dlerror());
		return;
	}
	if (orientation < PORTRAIT || orientation > HOME_LEFT) {
		orientation = PORTRAIT;
	}
	put_away();
	window = SEND1(id, SEND(id, objc_getClass("UIWindow"), "alloc"), "initWithWindowScene:", id, scene);
	SEND1(void, window, "setUserInteractionEnabled:", BOOL, NO);   /* touches go on to what is below */
	SEND1(void, window, "setBackgroundColor:", id, SEND(id, objc_getClass("UIColor"), "clearColor"));
	SEND1(void, window, "setWindowLevel:", double, level != NULL ? *level : 3000);
	if (answers(window, "_setSecure:")) {
		SEND1(void, window, "_setSecure:", BOOL, YES);          /* on the lock screen too */
	}
	id root = SEND(id, SEND(id, SEND(id, objc_getClass("UIViewController"), "alloc"), "init"), "autorelease");
	SEND1(void, SEND(id, root, "view"), "setBackgroundColor:", id, SEND(id, objc_getClass("UIColor"), "clearColor"));
	SEND1(void, window, "setRootViewController:", id, root);
	SEND1(void, window, "setHidden:", BOOL, NO);
	if (answers(window, "_setRotatableViewOrientation:duration:force:")) {
		((void (*)(id, SEL, long, double, BOOL))objc_msgSend)(window,
		    sel_registerName("_setRotatableViewOrientation:duration:force:"), orientation, 0, YES);
	}
	pill = SEND(id, SEND(id, objc_getClass("PNPChargingStatusViewController"), "alloc"), "init");
	pill_edge = edge_seen(orientation);
	pill_orientation = orientation;
	(void)SEND(id, pill, "view");           /* makes the pill, which the state is for */
	SEND1(void, pill, "setDeviceState:", id, state_of_pen(pill_edge, orientation, 0));
	pen_say("hakios: pen: pill at edge %lu, orientation %ld\n", pill_edge, orientation);
	show_battery();
	((void (*)(id, SEL, id, BOOL, id))objc_msgSend)(root, sel_registerName("presentViewController:animated:completion:"),
	    pill, YES, nil);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, SHOWN_NS), dispatch_get_main_queue(), ^{
		if (mine == shown) {
			leave();
		}
	});
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, GONE_NS), dispatch_get_main_queue(), ^{
		if (mine == shown) {
			put_away();
		}
	});
}

/* an exception here would take SpringBoard down with it */
static void
guarded(void (*work)(void))
{
	@try {
		work();
	} @catch (id exception) {
		pen_say("hakios: pen: %s\n", SEND(const char *, SEND(id, exception, "description"), "UTF8String"));
	}
}

__attribute__((constructor)) static void
pen_start(void)
{
	static int dock_token;

	if (strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	void (^changed)(int) = ^(int token) {
		(void)token;
		guarded(show_battery);
	};
	notify_register_dispatch("com.hakios.pen.battery", &battery_token, dispatch_get_main_queue(), changed);
	notify_register_dispatch("com.hakios.pen.charge", &charge_token, dispatch_get_main_queue(), changed);
	notify_register_dispatch("com.hakios.pen.dock", &dock_token, dispatch_get_main_queue(), ^(int token) {
		uint64_t attached = 0;

		notify_get_state(token, &attached);
		guarded(attached != 0 ? show : leave);
	});
}
