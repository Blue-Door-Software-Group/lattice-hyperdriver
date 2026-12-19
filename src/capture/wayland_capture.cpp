#include "capture/wayland_capture.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

namespace hd::capture {

struct Output {
    wl_output* o = nullptr;
    std::string name;
};

struct WaylandCapture::Impl {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_shm* shm = nullptr;
    ext_output_image_capture_source_manager_v1* source_mgr = nullptr;
    ext_image_copy_capture_manager_v1* copy_mgr = nullptr;
    std::vector<Output> outputs;
    std::string output_name;

    ext_image_capture_source_v1* source = nullptr;
    ext_image_copy_capture_session_v1* session = nullptr;
    int w = 0, h = 0;
    int geometry_gen = 0;  // +1 each time the capture size changes
    bool rgb_order = false;
    std::vector<uint32_t> shm_formats;
    bool constraints_done = false, stopped = false;
    bool resized = false;  // new constraints arrived after the first set (the output's size or format changed)

    // the capture buffer
    int fd = -1;
    uint8_t* mem = nullptr;
    size_t mem_size = 0;
    int stride = 0;
    wl_buffer* buffer = nullptr;

    // the frame in flight
    ext_image_copy_capture_frame_v1* frame = nullptr;
    bool frame_ready = false, frame_failed = false;
    uint32_t fail_reason = 0;

    ~Impl() {
        if (frame) ext_image_copy_capture_frame_v1_destroy(frame);
        if (buffer) wl_buffer_destroy(buffer);
        if (mem) munmap(mem, mem_size);
        if (fd >= 0) close(fd);
        if (session) ext_image_copy_capture_session_v1_destroy(session);
        if (source) ext_image_capture_source_v1_destroy(source);
        if (display) wl_display_disconnect(display);
    }

    bool MakeBuffer(std::string* err);  // (re)allocate the capture buffer for the current constraints

    // dispatch with a timeout: false on timeout or error
    bool Dispatch(int timeout_ms) {
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        wl_display_flush(display);
        pollfd p{wl_display_get_fd(display), POLLIN, 0};
        const int r = poll(&p, 1, timeout_ms);
        if (r <= 0) {
            wl_display_cancel_read(display);
            return false;
        }
        if (wl_display_read_events(display) != 0) return false;
        return wl_display_dispatch_pending(display) >= 0;
    }
};

namespace {

void OutputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
void OutputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
void OutputDone(void*, wl_output*) {}
void OutputScale(void*, wl_output*, int32_t) {}
void OutputName(void* data, wl_output*, const char* name) { static_cast<Output*>(data)->name = name; }
void OutputDescription(void*, wl_output*, const char*) {}
const wl_output_listener kOutput = {OutputGeometry, OutputMode, OutputDone, OutputScale, OutputName, OutputDescription};

void Global(void* data, wl_registry* reg, uint32_t id, const char* iface, uint32_t version) {
    auto* I = static_cast<WaylandCapture::Impl*>(data);
    const std::string n = iface;
    if (n == wl_shm_interface.name) {
        I->shm = static_cast<wl_shm*>(wl_registry_bind(reg, id, &wl_shm_interface, 1));
    } else if (n == wl_output_interface.name && version >= 4) {
        I->outputs.push_back({});
        I->outputs.back().o = static_cast<wl_output*>(wl_registry_bind(reg, id, &wl_output_interface, 4));
    } else if (n == ext_output_image_capture_source_manager_v1_interface.name) {
        I->source_mgr = static_cast<ext_output_image_capture_source_manager_v1*>(
            wl_registry_bind(reg, id, &ext_output_image_capture_source_manager_v1_interface, 1));
    } else if (n == ext_image_copy_capture_manager_v1_interface.name) {
        I->copy_mgr = static_cast<ext_image_copy_capture_manager_v1*>(
            wl_registry_bind(reg, id, &ext_image_copy_capture_manager_v1_interface, 1));
    }
}
void GlobalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegistry = {Global, GlobalRemove};

void SessionBufferSize(void* data, ext_image_copy_capture_session_v1*, uint32_t w, uint32_t h) {
    auto* I = static_cast<WaylandCapture::Impl*>(data);
    if (I->constraints_done) {  // a new set of constraints: start over
        I->constraints_done = false;
        I->shm_formats.clear();
    }
    I->w = static_cast<int>(w);
    I->h = static_cast<int>(h);
}
void SessionShmFormat(void* data, ext_image_copy_capture_session_v1*, uint32_t f) {
    auto* I = static_cast<WaylandCapture::Impl*>(data);
    if (I->constraints_done) {
        I->constraints_done = false;
        I->shm_formats.clear();
    }
    I->shm_formats.push_back(f);
}
void SessionDmabufDevice(void*, ext_image_copy_capture_session_v1*, wl_array*) {}
void SessionDmabufFormat(void*, ext_image_copy_capture_session_v1*, uint32_t, wl_array*) {}
void SessionDone(void* data, ext_image_copy_capture_session_v1*) {
    auto* I = static_cast<WaylandCapture::Impl*>(data);
    if (I->buffer) I->resized = true;  // constraints after the buffer exists: it must be made again
    I->constraints_done = true;
}
void SessionStopped(void* data, ext_image_copy_capture_session_v1*) { static_cast<WaylandCapture::Impl*>(data)->stopped = true; }
const ext_image_copy_capture_session_v1_listener kSession = {SessionBufferSize, SessionShmFormat, SessionDmabufDevice,
                                                             SessionDmabufFormat, SessionDone, SessionStopped};

void FrameTransform(void*, ext_image_copy_capture_frame_v1*, uint32_t) {}
void FrameDamage(void*, ext_image_copy_capture_frame_v1*, int32_t, int32_t, int32_t, int32_t) {}
void FramePresentation(void*, ext_image_copy_capture_frame_v1*, uint32_t, uint32_t, uint32_t) {}
void FrameReady(void* data, ext_image_copy_capture_frame_v1*) { static_cast<WaylandCapture::Impl*>(data)->frame_ready = true; }
void FrameFailed(void* data, ext_image_copy_capture_frame_v1*, uint32_t reason) {
    auto* I = static_cast<WaylandCapture::Impl*>(data);
    I->frame_failed = true;
    I->fail_reason = reason;
}
const ext_image_copy_capture_frame_v1_listener kFrame = {FrameTransform, FrameDamage, FramePresentation, FrameReady,
                                                         FrameFailed};

}  // namespace

WaylandCapture::WaylandCapture() : impl_(std::make_unique<Impl>()) {}
WaylandCapture::~WaylandCapture() = default;
int WaylandCapture::Width() const { return impl_->w; }
int WaylandCapture::GeometryGeneration() const { return impl_->geometry_gen; }
int WaylandCapture::Height() const { return impl_->h; }
const std::string& WaylandCapture::OutputName() const { return impl_->output_name; }
bool WaylandCapture::RgbOrder() const { return impl_->rgb_order; }

bool WaylandCapture::Open(const std::string& want, std::string* err) {
    Impl& I = *impl_;
    I.display = wl_display_connect(nullptr);
    if (!I.display) {
        *err = "cannot connect to the Wayland display (WAYLAND_DISPLAY / XDG_RUNTIME_DIR)";
        return false;
    }
    I.registry = wl_display_get_registry(I.display);
    wl_registry_add_listener(I.registry, &kRegistry, &I);
    wl_display_roundtrip(I.display);
    for (auto& o : I.outputs) wl_output_add_listener(o.o, &kOutput, &o);
    wl_display_roundtrip(I.display);
    if (!I.shm || !I.source_mgr || !I.copy_mgr) {
        *err = "the compositor does not offer ext-image-copy-capture-v1 (needs a wlroots 0.19+ compositor such as labwc)";
        return false;
    }
    wl_output* out = nullptr;
    for (auto& o : I.outputs)
        if (want.empty() || o.name == want) {
            out = o.o;
            I.output_name = o.name;
            break;
        }
    if (!out) {
        *err = "no output named " + want;
        return false;
    }
    I.source = ext_output_image_capture_source_manager_v1_create_source(I.source_mgr, out);
    I.session = ext_image_copy_capture_manager_v1_create_session(
        I.copy_mgr, I.source, CaptureCursor() ? EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS : 0);
    ext_image_copy_capture_session_v1_add_listener(I.session, &kSession, &I);
    while (!I.constraints_done && !I.stopped)
        if (!I.Dispatch(2000)) {
            *err = "no capture constraints from the compositor";
            return false;
        }
    return I.MakeBuffer(err);
}

bool WaylandCapture::Impl::MakeBuffer(std::string* err) {
    Impl& I = *this;
    if (I.buffer) wl_buffer_destroy(I.buffer), I.buffer = nullptr;
    if (I.mem) munmap(I.mem, I.mem_size), I.mem = nullptr;
    if (I.fd >= 0) close(I.fd), I.fd = -1;
    uint32_t fmt = 0;
    bool ok = false;
    for (uint32_t f : I.shm_formats)
        if (f == WL_SHM_FORMAT_XRGB8888 || f == WL_SHM_FORMAT_ARGB8888 || f == WL_SHM_FORMAT_XBGR8888 ||
            f == WL_SHM_FORMAT_ABGR8888) {
            fmt = f;
            I.rgb_order = f == WL_SHM_FORMAT_XBGR8888 || f == WL_SHM_FORMAT_ABGR8888;
            ok = true;
            break;
        }
    if (!ok || I.w <= 0 || I.h <= 0) {
        *err = "no 32-bit RGB shm capture format (size " + std::to_string(I.w) + "x" + std::to_string(I.h) +
               ", formats";
        for (uint32_t f : I.shm_formats) {
            char b[16];
            std::snprintf(b, sizeof(b), " 0x%08x", f);
            *err += b;
        }
        *err += ")";
        return false;
    }
    I.stride = I.w * 4;
    I.mem_size = static_cast<size_t>(I.stride) * I.h;
    I.fd = memfd_create("hd-capture", MFD_CLOEXEC);
    if (I.fd < 0 || ftruncate(I.fd, static_cast<off_t>(I.mem_size)) != 0) {
        *err = "memfd";
        return false;
    }
    I.mem = static_cast<uint8_t*>(mmap(nullptr, I.mem_size, PROT_READ | PROT_WRITE, MAP_SHARED, I.fd, 0));
    wl_shm_pool* pool = wl_shm_create_pool(I.shm, I.fd, static_cast<int32_t>(I.mem_size));
    I.buffer = wl_shm_pool_create_buffer(pool, 0, I.w, I.h, I.stride, fmt);
    wl_shm_pool_destroy(pool);
    return true;
}

bool WaylandCapture::Next(const uint8_t** px, int* stride, int timeout_ms, std::string* err) {
    Impl& I = *impl_;
    if (I.stopped) {
        *err = "capture session stopped by the compositor";
        return false;
    }
    if (I.resized && !I.frame) {  // the output changed size: a new buffer, and the caller hears of it once
        while (!I.constraints_done && !I.stopped)
            if (!I.Dispatch(2000)) {
                *err = "no capture constraints from the compositor after a change";
                return false;
            }
        I.resized = false;
        if (!I.MakeBuffer(err)) return false;
        ++I.geometry_gen;
    }
    if (!I.frame) {  // request the next frame
        I.frame = ext_image_copy_capture_session_v1_create_frame(I.session);
        ext_image_copy_capture_frame_v1_add_listener(I.frame, &kFrame, &I);
        ext_image_copy_capture_frame_v1_attach_buffer(I.frame, I.buffer);
        ext_image_copy_capture_frame_v1_damage_buffer(I.frame, 0, 0, I.w, I.h);
        ext_image_copy_capture_frame_v1_capture(I.frame);
        I.frame_ready = I.frame_failed = false;
    }
    while (!I.frame_ready && !I.frame_failed) {
        if (!I.Dispatch(timeout_ms)) return false;  // no change within the timeout: the frame stays requested
    }
    const bool ok = I.frame_ready;
    ext_image_copy_capture_frame_v1_destroy(I.frame);
    I.frame = nullptr;
    if (!ok && I.fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
        I.resized = true;  // new constraints are on their way (or here): the next call makes the new buffer
        return false;
    }
    if (!ok) {
        *err = "capture failed (reason " + std::to_string(I.fail_reason) + ")";
        return false;
    }
    *px = I.mem;
    *stride = I.stride;
    return true;
}

}  // namespace hd::capture
