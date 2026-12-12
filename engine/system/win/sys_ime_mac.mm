#ifdef __APPLE__
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

static NSRect g_imeScreenRect = { {0, 0}, {1, 1} };
static bool g_imeRectValid = false;
static bool g_imeSwizzled = false;

static NSRect (*s_origFirstRect)(id, SEL, NSRange, NSRangePointer) = nullptr;

static NSRect PobImeFirstRect(id self, SEL _cmd, NSRange range, NSRangePointer actualRange) {
    if (g_imeRectValid) {
        if (actualRange) {
            *actualRange = range;
        }
        return g_imeScreenRect;
    }
    if (s_origFirstRect) {
        return s_origFirstRect(self, _cmd, range, actualRange);
    }
    return NSZeroRect;
}

extern "C" void PobMacSetImeCursorRect(GLFWwindow* wnd, int x, int y, int w, int h) {
    if (!wnd) return;
    NSWindow* nsWin = glfwGetCocoaWindow(wnd);
    if (!nsWin) return;
    NSView* view = [nsWin contentView];
    if (!view) return;

    if (!g_imeSwizzled) {
        g_imeSwizzled = true;
        SEL sel = @selector(firstRectForCharacterRange:actualRange:);
        Method m = class_getInstanceMethod([view class], sel);
        if (m) {
            s_origFirstRect = (NSRect (*)(id, SEL, NSRange, NSRangePointer))method_getImplementation(m);
            method_setImplementation(m, (IMP)PobImeFirstRect);
        }
    }

    int winW = 0, winH = 0;
    glfwGetWindowSize(wnd, &winW, &winH);
    NSRect viewBounds = [view bounds];
    CGFloat scaleX = (winW > 0 && viewBounds.size.width > 0) ? (viewBounds.size.width / (CGFloat)winW) : 1.0;
    CGFloat scaleY = (winH > 0 && viewBounds.size.height > 0) ? (viewBounds.size.height / (CGFloat)winH) : 1.0;

    CGFloat rx = (CGFloat)x * scaleX;
    CGFloat rw = (w > 0 ? (CGFloat)w : 1.0) * scaleX;
    CGFloat rh = (h > 0 ? (CGFloat)h : 20.0) * scaleY;
    CGFloat ry = viewBounds.size.height - ((CGFloat)y * scaleY + rh);

    NSRect localRect = NSMakeRect(rx, ry, rw, rh);
    NSRect winRect = [view convertRect:localRect toView:nil];
    g_imeScreenRect = [nsWin convertRectToScreen:winRect];
    g_imeRectValid = true;
}
#endif
