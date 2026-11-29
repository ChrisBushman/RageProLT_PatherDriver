/* dvd_play_test: drive DVDPlayback directly (no DVD Player GUI): open a VIDEO_TS folder, play it into a Carbon window on the main display for N seconds and print
 * state / elapsed time / errors every second.  All calls run from Carbon event-loop timers (DVDOpenMediaFile deadlocks when no loop is running).
 * Build: cc -o dvd_play_test dvd_play_test.c -framework Carbon -framework ApplicationServices -framework DVDPlayback
 * Usage: dvd_play_test /Volumes/TESTDVD/VIDEO_TS [seconds]   (run in the GUI session, DVD Player not running) */
#include <Carbon/Carbon.h>
#include <DVDPlayback/DVDPlayback.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *path; static int secs, tick; static WindowRef win; static FSRef ref;
static void ev(DVDEventCode c, UInt32 a, UInt32 b, UInt32 r) { printf("  event %lu: %lu %lu\n", (unsigned long)c, (unsigned long)a, (unsigned long)b); fflush(stdout); }
#define SAY(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)
/* the Terminal that rungui opens must never be in front: hide every process named Terminal, then take the front */
static void hide_terminal(void)
{
    ProcessSerialNumber p = { 0, kNoProcess };
    while (GetNextProcess(&p) == noErr) {
        ProcessInfoRec i; Str255 nm; nm[0] = 0; i.processInfoLength = sizeof i; i.processName = nm; i.processAppSpec = NULL;
        if (GetProcessInformation(&p, &i) == noErr && nm[0] == 8 && memcmp(nm + 1, "Terminal", 8) == 0) ShowHideProcess(&p, false);
    }
}
static void raise_(EventLoopTimerRef t, void *u) { ProcessSerialNumber psn = { 0, kCurrentProcess }; hide_terminal(); SetFrontProcess(&psn); SelectWindow(win); BringToFront(win); }
static void setup(EventLoopTimerRef t, void *u)
{
    OSStatus s; Boolean valid = 0, sup = 0; CGDirectDisplayID d = CGMainDisplayID(); UInt16 w = 0, h = 0;
    s = DVDInitialize(); SAY("DVDInitialize %ld\n", (long)s);
    s = DVDSetVideoPort(GetWindowPort(win)); SAY("DVDSetVideoPort %ld\n", (long)s);                    /* documented order: port first (loads the video driver bundle) */
    s = DVDSetVideoDevice(GetMainDevice()); SAY("DVDSetVideoDevice(main) %ld\n", (long)s);
    s = DVDIsSupportedDisplay(d, &sup); SAY("DVDIsSupportedDisplay(main) -> %ld %d\n", (long)s, (int)sup);
    s = FSPathMakeRef((const UInt8 *)path, &ref, NULL); SAY("FSPathMakeRef %s -> %ld\n", path, (long)s);
    s = DVDIsValidMediaRef(&ref, &valid); SAY("DVDIsValidMediaRef -> %ld valid %d\n", (long)s, (int)valid);
    { DVDEventCode codes[] = { kDVDEventPlayback, kDVDEventTitleTime, kDVDEventError }; UInt32 id = 0; DVDRegisterEventCallBack(ev, codes, 3, 0, &id); }
    s = DVDOpenMediaFile(&ref); SAY("DVDOpenMediaFile %ld\n", (long)s);
    DVDGetNativeVideoSize(&w, &h); SAY("native video size %ux%u\n", w, h);
    s = DVDPlay(); SAY("DVDPlay %ld\n", (long)s);
    if (getenv("DVDSTUB_SUB")) {                                                                                  /* turn the first sub-picture stream on */
        UInt16 n = 0; Boolean on = 0;
        s = DVDGetSubPictureStream(&n); SAY("DVDGetSubPictureStream %ld stream %u\n", (long)s, (unsigned)n);
        s = DVDSetSubPictureStream(0); SAY("DVDSetSubPictureStream(0) %ld\n", (long)s);
        s = DVDDisplaySubPicture(true); SAY("DVDDisplaySubPicture(true) %ld\n", (long)s);
        s = DVDIsDisplayingSubPicture(&on); SAY("DVDIsDisplayingSubPicture %ld %d\n", (long)s, (int)on);
    }
}
/* keyboard for menu tests (DVDSTUB_KEYS=1): arrows = move, return/enter = activate, m = root menu, t = title menu, q = quit */
static OSStatus keyh(EventHandlerCallRef c, EventRef e, void *u)
{
    UInt32 k = 0; OSStatus s = -1; Boolean on = 0; DVDMenu mn = 0; const char *what = 0;
    GetEventParameter(e, kEventParamKeyCode, typeUInt32, NULL, sizeof k, NULL, &k);
    SAY("KEYRAW %lu\n", (unsigned long)k);
    switch (k) {
    case 126: what = "up"; s = DVDDoUserNavigation(kDVDUserNavigationMoveUp); break;
    case 125: what = "down"; s = DVDDoUserNavigation(kDVDUserNavigationMoveDown); break;
    case 123: what = "left"; s = DVDDoUserNavigation(kDVDUserNavigationMoveLeft); break;
    case 124: what = "right"; s = DVDDoUserNavigation(kDVDUserNavigationMoveRight); break;
    case 36: case 76: what = "enter"; s = DVDDoUserNavigation(kDVDUserNavigationEnter); break;
    case 46: what = "root menu"; s = DVDGoToMenu(kDVDMenuRoot); break;
    case 17: what = "title menu"; s = DVDGoToMenu(kDVDMenuTitle); break;
    case 12: QuitApplicationEventLoop(); return noErr;
    default: return eventNotHandledErr;
    }
    DVDIsOnMenu(&on, &mn);
    SAY("KEY %s -> %ld; onMenu %d menu %d\n", what, (long)s, (int)on, (int)mn);
    return noErr;
}
static OSStatus mouseh(EventHandlerCallRef c, EventRef e, void *u)
{
    Point pt; SInt32 idx = -1; OSStatus s; GrafPtr old; Boolean on = 0; DVDMenu mn = 0;
    GetEventParameter(e, kEventParamMouseLocation, typeQDPoint, NULL, sizeof pt, NULL, &pt);   /* global */
    GetPort(&old); SetPort(GetWindowPort(win)); GlobalToLocal(&pt);
    s = DVDDoMenuClick(pt, &idx); SetPort(old); DVDIsOnMenu(&on, &mn);
    SAY("CLICK local %d,%d -> %ld idx %ld; onMenu %d menu %d\n", (int)pt.h, (int)pt.v, (long)s, (long)idx, (int)on, (int)mn);
    if (on && idx >= 0) DVDDoUserNavigation(kDVDUserNavigationEnter);
    return noErr;
}
static void poll(EventLoopTimerRef t, void *u)
{
    { Boolean om = 0; DVDMenu mm = 0; DVDIsOnMenu(&om, &mm); SAY("onMenu %d menu %d\n", (int)om, (int)mm); }
    DVDState st = 0; DVDTimePosition tp = 0; UInt16 fr = 0; OSStatus e1 = DVDGetState(&st), e2 = DVDGetTime(kDVDTimeCodeElapsedSeconds, &tp, &fr);
    SAY("t=%2d state %ld (err %ld) elapsed %ld s (err %ld)\n", tick, (long)st, (long)e1, (long)tp, (long)e2);
    if (++tick >= secs) QuitApplicationEventLoop();
}
int main(int argc, char **argv)
{
    Rect r = { 60, 40, 60 + 480, 40 + 720 }; EventLoopTimerRef t1, t2;
    /* app-bundle mode: ~/dvdtest.conf = "path", "secs", then KEY=VAL lines exported to the environment (an app launched by `open` has no shell environment) */
    { FILE *f = fopen("/Users/sam/dvdtest.conf", "r"); static char pb[512], ln[256]; int n = 0;
      if (f) { freopen("/Users/sam/menu.out", "w", stdout); freopen("/Users/sam/menu.out", "a", stderr);
        while (fgets(ln, sizeof ln, f)) { char *nl = strchr(ln, '\n'); if (nl) *nl = 0; if (n == 0) { strcpy(pb, ln); } else if (n == 1) { secs = atoi(ln); } else if (strchr(ln, '=')) { char *v = strchr(ln, '='); *v++ = 0; setenv(ln, v, 1); } n++; }
        fclose(f); { static char sb[16]; static char *av[3]; sprintf(sb, "%d", secs); av[0] = argv[0]; av[1] = pb; av[2] = sb; argc = 3; argv = av; } } }
    path = argc > 1 ? argv[1] : "/Volumes/TESTDVD/VIDEO_TS"; secs = argc > 2 ? atoi(argv[2]) : 15;
    InitCursor();
    { ProcessSerialNumber psn = { 0, kCurrentProcess }; TransformProcessType(&psn, kProcessTransformToForegroundApplication); SetFrontProcess(&psn); }   /* in front of the Terminal that rungui opens */
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &r, &win); ShowWindow(win); SelectWindow(win); BringToFront(win);
    { const char *dl = getenv("DVDSTUB_DELAY"); InstallEventLoopTimer(GetCurrentEventLoop(), dl ? (double)atoi(dl) : 0.5, 0, NewEventLoopTimerUPP(setup), NULL, &t1); }   /* DVDSTUB_DELAY: seconds before DVDInitialize (time to attach a debugger) */
    InstallEventLoopTimer(GetCurrentEventLoop(), 3.0, 1.0, NewEventLoopTimerUPP(poll), NULL, &t2);
    InstallEventLoopTimer(GetCurrentEventLoop(), 2.0, 2.0, NewEventLoopTimerUPP(raise_), NULL, &t2);
    { EventTypeSpec ts[2] = { { kEventClassKeyboard, kEventRawKeyDown }, { kEventClassKeyboard, kEventRawKeyRepeat } }; InstallApplicationEventHandler(NewEventHandlerUPP(keyh), 2, ts, NULL, NULL); InstallWindowEventHandler(win, NewEventHandlerUPP(keyh), 2, ts, NULL, NULL); }
    { EventTypeSpec ms = { kEventClassMouse, kEventMouseDown }; InstallApplicationEventHandler(NewEventHandlerUPP(mouseh), 1, &ms, NULL, NULL); }
    RunApplicationEventLoop();
    DVDCloseMediaFile(); DVDDispose(); SAY("done\n"); return 0;
}
