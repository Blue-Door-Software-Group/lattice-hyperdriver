#include "input/input_sink.h"

#include <memory>

#include <set>

#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <map>
#include <thread>

namespace hd::input {

namespace {

constexpr int kAbsMax = 32767;
const int kButtons[3] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};

void Pause(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

int OpenDevice(const char* name, bool pointer, std::string* err) {
    const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        *err = std::string("open /dev/uinput: ") + std::strerror(errno) + " (udev rule + input group, see README)";
        return -1;
    }
    if (pointer) {
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        for (int b : kButtons) ioctl(fd, UI_SET_KEYBIT, b);
        ioctl(fd, UI_SET_EVBIT, EV_ABS);
        ioctl(fd, UI_SET_ABSBIT, ABS_X);
        ioctl(fd, UI_SET_ABSBIT, ABS_Y);
        ioctl(fd, UI_SET_EVBIT, EV_REL);
        ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
        ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
        for (int axis : {ABS_X, ABS_Y}) {
            uinput_abs_setup a{};
            a.code = static_cast<uint16_t>(axis);
            a.absinfo.minimum = 0;
            a.absinfo.maximum = kAbsMax;
            ioctl(fd, UI_ABS_SETUP, &a);
        }
    } else {
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        for (int k = KEY_ESC; k <= KEY_MICMUTE; ++k) ioctl(fd, UI_SET_KEYBIT, k);
    }
    uinput_setup s{};
    s.id.bustype = BUS_USB;
    s.id.vendor = 0x1d6b;  // Linux Foundation (virtual)
    s.id.product = pointer ? 0x0101 : 0x0102;
    std::snprintf(s.name, UINPUT_MAX_NAME_SIZE, "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, &s) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        *err = std::string("uinput device setup: ") + std::strerror(errno);
        close(fd);
        return -1;
    }
    return fd;
}

const std::map<std::string, int>& KeyNames() {
    static const std::map<std::string, int> m = [] {
        std::map<std::string, int> k = {
            {"ctrl", KEY_LEFTCTRL}, {"control", KEY_LEFTCTRL}, {"shift", KEY_LEFTSHIFT}, {"alt", KEY_LEFTALT},
            {"super", KEY_LEFTMETA}, {"meta", KEY_LEFTMETA}, {"win", KEY_LEFTMETA}, {"cmd", KEY_LEFTMETA},
            {"enter", KEY_ENTER}, {"return", KEY_ENTER}, {"esc", KEY_ESC}, {"escape", KEY_ESC}, {"tab", KEY_TAB},
            {"backspace", KEY_BACKSPACE}, {"delete", KEY_DELETE}, {"del", KEY_DELETE}, {"insert", KEY_INSERT},
            {"space", KEY_SPACE}, {"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT}, {"right", KEY_RIGHT},
            {"home", KEY_HOME}, {"end", KEY_END}, {"pageup", KEY_PAGEUP}, {"page_up", KEY_PAGEUP},
            {"pagedown", KEY_PAGEDOWN}, {"page_down", KEY_PAGEDOWN}, {"capslock", KEY_CAPSLOCK},
            {"print", KEY_SYSRQ}, {"minus", KEY_MINUS}, {"equal", KEY_EQUAL}, {"plus", KEY_EQUAL},
            {"comma", KEY_COMMA}, {"period", KEY_DOT}, {"slash", KEY_SLASH}, {"semicolon", KEY_SEMICOLON},
            {"apostrophe", KEY_APOSTROPHE}, {"grave", KEY_GRAVE}, {"backslash", KEY_BACKSLASH},
            {"bracketleft", KEY_LEFTBRACE}, {"bracketright", KEY_RIGHTBRACE}};
        const int fk[12] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12};
        for (int i = 0; i < 12; ++i) k["f" + std::to_string(i + 1)] = fk[i];
        const char* letters = "qwertyuiopasdfghjklzxcvbnm";
        const int lk[26] = {KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P, KEY_A, KEY_S, KEY_D,
                            KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M};
        for (int i = 0; i < 26; ++i) k[std::string(1, letters[i])] = lk[i];
        const int dk[10] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
        for (int i = 0; i < 10; ++i) k[std::string(1, static_cast<char>('0' + i))] = dk[i];
        return k;
    }();
    return m;
}

// US layout: character -> (key, shift)
bool CharKey(char c, int* key, bool* shift) {
    static const std::map<char, std::pair<int, bool>> sym = {
        {' ', {KEY_SPACE, false}},  {'\t', {KEY_TAB, false}},      {'\n', {KEY_ENTER, false}},
        {'-', {KEY_MINUS, false}},  {'_', {KEY_MINUS, true}},      {'=', {KEY_EQUAL, false}},
        {'+', {KEY_EQUAL, true}},   {'[', {KEY_LEFTBRACE, false}}, {'{', {KEY_LEFTBRACE, true}},
        {']', {KEY_RIGHTBRACE, false}}, {'}', {KEY_RIGHTBRACE, true}}, {'\\', {KEY_BACKSLASH, false}},
        {'|', {KEY_BACKSLASH, true}}, {';', {KEY_SEMICOLON, false}}, {':', {KEY_SEMICOLON, true}},
        {'\'', {KEY_APOSTROPHE, false}}, {'"', {KEY_APOSTROPHE, true}}, {',', {KEY_COMMA, false}},
        {'<', {KEY_COMMA, true}},   {'.', {KEY_DOT, false}},       {'>', {KEY_DOT, true}},
        {'/', {KEY_SLASH, false}},  {'?', {KEY_SLASH, true}},      {'`', {KEY_GRAVE, false}},
        {'~', {KEY_GRAVE, true}},   {'!', {KEY_1, true}},          {'@', {KEY_2, true}},
        {'#', {KEY_3, true}},       {'$', {KEY_4, true}},          {'%', {KEY_5, true}},
        {'^', {KEY_6, true}},       {'&', {KEY_7, true}},          {'*', {KEY_8, true}},
        {'(', {KEY_9, true}},       {')', {KEY_0, true}}};
    if (std::isalpha(static_cast<unsigned char>(c))) {
        *key = KeyNames().at(std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(c)))));
        *shift = std::isupper(static_cast<unsigned char>(c));
        return true;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
        *key = KeyNames().at(std::string(1, c));
        *shift = false;
        return true;
    }
    auto it = sym.find(c);
    if (it == sym.end()) return false;
    *key = it->second.first;
    *shift = it->second.second;
    return true;
}

}  // namespace

// the uinput devices behind InputSink
struct InputSink::Impl {
    ~Impl();
    bool Open(std::string* err);
    void Move(double fx, double fy);
    void Click(int button, int count);
    void Down(int button);
    void Up(int button);
    void Scroll(int dy, int dx);
    bool Keys(const std::vector<std::string>& keys);
    std::string Type(const std::string& text);
    void ReleaseAll();
    void Emit(int fd, int type, int code, int value);
    void Sync(int fd);
    int ptr_ = -1, kbd_ = -1;
    std::set<int> held_ptr_, held_kbd_;
};


InputSink::Impl::~Impl() {
    ReleaseAll();
    for (int fd : {ptr_, kbd_})
        if (fd >= 0) {
            ioctl(fd, UI_DEV_DESTROY);
            close(fd);
        }
}

bool InputSink::Impl::Open(std::string* err) {
    ptr_ = OpenDevice("Hyperdriver pointer", true, err);
    if (ptr_ < 0) return false;
    kbd_ = OpenDevice("Hyperdriver keyboard", false, err);
    if (kbd_ < 0) return false;
    Pause(300);  // let the compositor pick the new devices up
    return true;
}

void InputSink::Impl::Emit(int fd, int type, int code, int value) {
    input_event e{};
    e.type = static_cast<uint16_t>(type);
    e.code = static_cast<uint16_t>(code);
    e.value = value;
    (void)!write(fd, &e, sizeof(e));
}

void InputSink::Impl::Sync(int fd) { Emit(fd, EV_SYN, SYN_REPORT, 0); }

void InputSink::Impl::Move(double fx, double fy) {
    fx = std::clamp(fx, 0.0, 1.0), fy = std::clamp(fy, 0.0, 1.0);
    Emit(ptr_, EV_ABS, ABS_X, static_cast<int>(fx * kAbsMax + 0.5));
    Emit(ptr_, EV_ABS, ABS_Y, static_cast<int>(fy * kAbsMax + 0.5));
    Sync(ptr_);
}

void InputSink::Impl::Down(int b) {
    Emit(ptr_, EV_KEY, kButtons[b], 1);
    Sync(ptr_);
    held_ptr_.insert(kButtons[b]);
}

void InputSink::Impl::Up(int b) {
    Emit(ptr_, EV_KEY, kButtons[b], 0);
    Sync(ptr_);
    held_ptr_.erase(kButtons[b]);
}

void InputSink::Impl::Click(int b, int count) {
    for (int i = 0; i < count; ++i) {
        Down(b);
        Pause(12);
        Up(b);
        if (i + 1 < count) Pause(60);
    }
}

void InputSink::Impl::Scroll(int dy, int dx) {
    for (int i = 0; i < std::abs(dy); ++i) Emit(ptr_, EV_REL, REL_WHEEL, dy > 0 ? 1 : -1), Sync(ptr_), Pause(8);
    for (int i = 0; i < std::abs(dx); ++i) Emit(ptr_, EV_REL, REL_HWHEEL, dx > 0 ? 1 : -1), Sync(ptr_), Pause(8);
}

bool InputSink::Impl::Keys(const std::vector<std::string>& keys) {
    std::vector<int> codes;
    for (auto k : keys) {
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) { return std::tolower(c); });
        // a single entry may itself be a chord ("ctrl+c")
        size_t start = 0;
        for (;;) {
            const size_t p = k.find('+', start);
            std::string part = k.substr(start, p == std::string::npos ? std::string::npos : p - start);
            if (part.empty()) part = "plus";
            auto it = KeyNames().find(part);
            if (it == KeyNames().end()) return false;
            codes.push_back(it->second);
            if (p == std::string::npos) break;
            start = p + 1;
        }
    }
    for (int c : codes) {
        Emit(kbd_, EV_KEY, c, 1);
        Sync(kbd_);
        held_kbd_.insert(c);
        Pause(8);
    }
    for (auto it = codes.rbegin(); it != codes.rend(); ++it) {
        Emit(kbd_, EV_KEY, *it, 0);
        Sync(kbd_);
        held_kbd_.erase(*it);
        Pause(8);
    }
    return true;
}

std::string InputSink::Impl::Type(const std::string& text) {
    std::string skipped;
    for (char c : text) {
        int key;
        bool shift;
        if (!CharKey(c, &key, &shift)) {
            skipped += c;
            continue;
        }
        if (shift) Emit(kbd_, EV_KEY, KEY_LEFTSHIFT, 1), Sync(kbd_);
        Emit(kbd_, EV_KEY, key, 1), Sync(kbd_);
        Emit(kbd_, EV_KEY, key, 0), Sync(kbd_);
        if (shift) Emit(kbd_, EV_KEY, KEY_LEFTSHIFT, 0), Sync(kbd_);
        Pause(6);
    }
    return skipped;
}

void InputSink::Impl::ReleaseAll() {
    for (int c : held_ptr_) Emit(ptr_, EV_KEY, c, 0);
    if (ptr_ >= 0) Sync(ptr_);
    for (int c : held_kbd_) Emit(kbd_, EV_KEY, c, 0);
    if (kbd_ >= 0) Sync(kbd_);
    held_ptr_.clear();
    held_kbd_.clear();
}

InputSink::InputSink() : impl_(std::make_unique<Impl>()) {}
InputSink::~InputSink() = default;
bool InputSink::Open(std::string* err) { return impl_->Open(err); }
void InputSink::Move(double fx, double fy) { impl_->Move(fx, fy); }
void InputSink::Click(int button, int count) { impl_->Click(button, count); }
void InputSink::Down(int button) { impl_->Down(button); }
void InputSink::Up(int button) { impl_->Up(button); }
void InputSink::Scroll(int dy, int dx) { impl_->Scroll(dy, dx); }
bool InputSink::Keys(const std::vector<std::string>& keys) { return impl_->Keys(keys); }
std::string InputSink::Type(const std::string& text) { return impl_->Type(text); }
void InputSink::ReleaseAll() { impl_->ReleaseAll(); }

}  // namespace hd::input
