#include "input/focused_field.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace hd::input {

// The focused element, refreshed in the background (~6 times a second, each query bounded by a short timeout so a
// hung app cannot stall it); Describe() only reads what is known (the action path never waits on another app).
struct FocusedField::Impl {
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::string desc;
    ~Impl() {
        stop = true;
        if (th.joinable()) th.join();
    }
};

namespace {

NSString* Str(AXUIElementRef e, CFStringRef attr) {
    CFTypeRef v = nullptr;
    if (AXUIElementCopyAttributeValue(e, attr, &v) != kAXErrorSuccess || !v) return nil;
    NSString* s = CFGetTypeID(v) == CFStringGetTypeID() ? [(__bridge NSString*)v copy] : nil;
    CFRelease(v);
    return s.length ? s : nil;
}

}  // namespace

namespace {

std::string Query() {
    @autoreleasepool {
        AXUIElementRef sys = AXUIElementCreateSystemWide();
        AXUIElementSetMessagingTimeout(sys, 0.15f);
        CFTypeRef f = nullptr;
        const AXError err = AXUIElementCopyAttributeValue(sys, kAXFocusedUIElementAttribute, &f);
        CFRelease(sys);
        if (err != kAXErrorSuccess || !f) return "";
        AXUIElementRef e = static_cast<AXUIElementRef>(f);
        // "text field", "search field", "button": the role's own description, lower case
        NSString* role = Str(e, kAXRoleDescriptionAttribute) ?: Str(e, kAXRoleAttribute) ?: @"element";
        // its name: the title, the label element's title, the description, else the placeholder
        NSString* name = Str(e, kAXTitleAttribute);
        if (!name) {
            CFTypeRef t = nullptr;
            if (AXUIElementCopyAttributeValue(e, kAXTitleUIElementAttribute, &t) == kAXErrorSuccess && t) {
                name = Str(static_cast<AXUIElementRef>(t), kAXValueAttribute) ?: Str(static_cast<AXUIElementRef>(t), kAXTitleAttribute);
                CFRelease(t);
            }
        }
        if (!name) name = Str(e, kAXDescriptionAttribute);
        if (!name) name = Str(e, kAXPlaceholderValueAttribute);
        CFRelease(f);
        std::string d = role.lowercaseString.UTF8String;
        if (name) d += " '" + std::string(name.UTF8String).substr(0, 60) + "'";
        return d;
    }
}

}  // namespace

FocusedField::FocusedField() : impl_(std::make_unique<Impl>()) {}
FocusedField::~FocusedField() = default;

void FocusedField::Start() {
    if (impl_->th.joinable() || !AXIsProcessTrusted()) return;
    impl_->th = std::thread([I = impl_.get()]() {
        while (!I->stop) {
            std::string d = Query();
            {
                std::lock_guard<std::mutex> g(I->mu);
                I->desc = std::move(d);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
    });
}

std::string FocusedField::Status() { return AXIsProcessTrusted() ? "accessibility API" : "accessibility not allowed"; }

std::string FocusedField::Describe() {  // never waits
    std::lock_guard<std::mutex> g(impl_->mu);
    return impl_->desc;
}

}  // namespace hd::input
