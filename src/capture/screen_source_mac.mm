// macOS screen capture (docs/mac-client.md): ScreenCaptureKit stream of one display, BGRA frames, cursor included.
// The filter excludes this app's own windows (panel, overlay), so they never reach the model and need no masks.
// ScreenCaptureKit marks frames whose content did not change as idle; those are skipped, so frames arrive only when
// the screen changed, as with the Linux back ends. Needs Screen Recording permission (System Settings → Privacy &
// Security); if the system withdraws it mid-session the stream stops and Next() reports why.

#include "capture/screen_source.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace hd::capture {
class MacScreenSource;
}

@interface HDStreamOutput : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic, assign) hd::capture::MacScreenSource* owner;
@end

namespace hd::capture {

class MacScreenSource : public ScreenSource {
public:
    ~MacScreenSource() override { Close(); }

    bool Open(const std::string& output, std::string* err) override {
        __block SCShareableContent* content = nil;
        __block NSError* cerr = nil;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                   onScreenWindowsOnly:YES
                                                     completionHandler:^(SCShareableContent* c, NSError* e) {
                                                         content = c;
                                                         cerr = e;
                                                         dispatch_semaphore_signal(done);
                                                     }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) != 0) {
            *err = "screen capture: no answer from ScreenCaptureKit";
            return false;
        }
        if (!content) {
            *err = std::string("screen capture: ") +
                   (cerr ? cerr.localizedDescription.UTF8String : "not allowed") +
                   " (System Settings → Privacy & Security → Screen Recording)";
            return false;
        }
        // the display: "" = the main one; else its number (CGDirectDisplayID) or position in the list ("0", "1")
        SCDisplay* display = nil;
        const CGDirectDisplayID main = CGMainDisplayID();
        for (SCDisplay* d in content.displays) {
            if (output.empty() ? d.displayID == main
                               : (std::to_string(d.displayID) == output)) {
                display = d;
                break;
            }
        }
        if (!display && !output.empty()) {
            const int i = std::atoi(output.c_str());
            if (i >= 0 && i < static_cast<int>(content.displays.count)) display = content.displays[static_cast<NSUInteger>(i)];
        }
        if (!display) display = content.displays.firstObject;
        if (!display) {
            *err = "screen capture: no display";
            return false;
        }
        name_ = std::to_string(display.displayID);
        // this app's windows are left out of the frames
        NSMutableArray<SCRunningApplication*>* self_apps = [NSMutableArray array];
        for (SCRunningApplication* a in content.applications)
            if (a.processID == getpid()) [self_apps addObject:a];
        SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display
                                                     excludingApplications:self_apps
                                                          exceptingWindows:@[]];
        // pixels: the display mode's pixel size (Retina: twice the points)
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display.displayID);
        w_ = mode ? static_cast<int>(CGDisplayModeGetPixelWidth(mode)) : static_cast<int>(display.width);
        h_ = mode ? static_cast<int>(CGDisplayModeGetPixelHeight(mode)) : static_cast<int>(display.height);
        if (mode) CGDisplayModeRelease(mode);
        SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
        cfg.width = static_cast<size_t>(w_);
        cfg.height = static_cast<size_t>(h_);
        cfg.pixelFormat = kCVPixelFormatType_32BGRA;
        cfg.showsCursor = CaptureCursor() ? YES : NO;
        cfg.minimumFrameInterval = CMTimeMake(1, 30);  // the client paces itself (fps); this only bounds the work
        cfg.queueDepth = 3;
        out_ = [[HDStreamOutput alloc] init];
        out_.owner = this;
        queue_ = dispatch_queue_create("hd.capture", DISPATCH_QUEUE_SERIAL);
        stream_ = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:out_];
        NSError* aerr = nil;
        if (![stream_ addStreamOutput:out_ type:SCStreamOutputTypeScreen sampleHandlerQueue:queue_ error:&aerr]) {
            *err = std::string("screen capture: ") + aerr.localizedDescription.UTF8String;
            return false;
        }
        __block NSError* serr = nil;
        dispatch_semaphore_t started = dispatch_semaphore_create(0);
        [stream_ startCaptureWithCompletionHandler:^(NSError* e) {
            serr = e;
            dispatch_semaphore_signal(started);
        }];
        dispatch_semaphore_wait(started, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
        if (serr) {
            *err = std::string("screen capture: ") + serr.localizedDescription.UTF8String +
                   " (System Settings → Privacy & Security → Screen Recording)";
            return false;
        }
        return true;
    }

    [[nodiscard]] int Width() const override { return w_; }
    [[nodiscard]] int Height() const override { return h_; }
    [[nodiscard]] const std::string& OutputName() const override { return name_; }
    [[nodiscard]] bool RgbOrder() const override { return false; }  // B, G, R, X
    [[nodiscard]] int GeometryGeneration() const override { return gen_; }
    [[nodiscard]] const char* Kind() const override { return "sck"; }

    bool Next(const uint8_t** px, int* stride, int timeout_ms, std::string* err) override {
        std::unique_lock<std::mutex> g(mu_);
        if (!cv_.wait_for(g, std::chrono::milliseconds(timeout_ms), [&] { return fresh_ || !stopped_.empty(); }))
            return false;
        if (!stopped_.empty()) {
            *err = stopped_;
            return false;
        }
        if (back_w_ != w_ || back_h_ != h_) {  // the display changed size: the caller sees a new generation first
            w_ = back_w_, h_ = back_h_;
            ++gen_;
            fresh_ = false;
            return false;
        }
        front_.swap(back_);
        front_stride_ = back_stride_;
        fresh_ = false;
        *px = front_.data();
        *stride = front_stride_;
        return true;
    }

    // capture queue: a complete (changed) frame
    void OnFrame(CMSampleBufferRef sb) {
        CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
        if (att && CFArrayGetCount(att) > 0) {
            NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(att, 0);
            NSNumber* status = info[SCStreamFrameInfoStatus];
            if (status && status.integerValue != SCFrameStatusComplete) return;  // idle: nothing changed
        }
        CVImageBufferRef img = CMSampleBufferGetImageBuffer(sb);
        if (!img) return;
        CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
        const int w = static_cast<int>(CVPixelBufferGetWidth(img)), h = static_cast<int>(CVPixelBufferGetHeight(img));
        const size_t stride = CVPixelBufferGetBytesPerRow(img);
        const auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(img));
        {
            std::lock_guard<std::mutex> g(mu_);
            back_.resize(stride * static_cast<size_t>(h));
            std::memcpy(back_.data(), base, back_.size());
            back_stride_ = static_cast<int>(stride);
            back_w_ = w, back_h_ = h;
            fresh_ = true;
        }
        CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
        cv_.notify_one();
    }

    void OnStopped(const std::string& why) {
        {
            std::lock_guard<std::mutex> g(mu_);
            stopped_ = "screen capture stopped: " + why +
                       " (is Screen Recording still allowed? System Settings → Privacy & Security)";
        }
        cv_.notify_one();
    }

private:
    void Close() {
        if (stream_) {
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            [stream_ stopCaptureWithCompletionHandler:^(NSError*) { dispatch_semaphore_signal(done); }];
            dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
            stream_ = nil;
        }
        if (out_) out_.owner = nullptr;
    }

    SCStream* stream_ = nil;
    HDStreamOutput* out_ = nil;
    dispatch_queue_t queue_ = nil;
    std::string name_;
    int w_ = 0, h_ = 0, gen_ = 0;
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<uint8_t> back_, front_;
    int back_stride_ = 0, front_stride_ = 0, back_w_ = 0, back_h_ = 0;
    bool fresh_ = false;
    std::string stopped_;
};

std::unique_ptr<ScreenSource> MakeScreenSource(const std::string&, const std::string&) {
    return std::make_unique<MacScreenSource>();
}

std::unique_ptr<ScreenSource> OpenScreenSource(const std::string& kind, const std::string& output,
                                               const std::string& restore_token_file, std::string* used,
                                               std::string* err) {
    auto s = MakeScreenSource(kind, restore_token_file);
    if (!s->Open(output, err)) return nullptr;
    *used = "sck";
    return s;
}

}  // namespace hd::capture

@implementation HDStreamOutput
- (void)stream:(SCStream*)stream didOutputSampleBuffer:(CMSampleBufferRef)sb ofType:(SCStreamOutputType)type {
    if (type == SCStreamOutputTypeScreen && self.owner) self.owner->OnFrame(sb);
}
- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    if (self.owner) self.owner->OnStopped(error.localizedDescription.UTF8String);
}
@end
