#pragma once

// Input injection (ADR 0001 D12 InputSink): an absolute pointer and a keyboard, the user's own devices untouched.
// Linux (input_sink_linux.cpp): uinput, an absolute pointer like QEMU's USB tablet (libinput reports absolute motion,
// the compositor maps it onto the output layout) and a keyboard; needs write access to /dev/uinput.
// Every pressed key / button is released by ReleaseAll() (and on destruction): no stuck inputs.

#include <memory>
#include <string>
#include <vector>

namespace hd::input {

class InputSink {
public:
    InputSink();
    ~InputSink();
    bool Open(std::string* err);
    // fx, fy in [0, 1] of the output layout (one display: the screen)
    void Move(double fx, double fy);
    void Click(int button /*0 left, 1 right, 2 middle*/, int count);
    void Down(int button);
    void Up(int button);
    void Scroll(int dy, int dx);  // wheel notches: dy > 0 up
    // key chord like "ctrl+shift+t" or names like "enter"; false if a key name is unknown
    bool Keys(const std::vector<std::string>& keys);
    // type text on a US layout; returns the characters that had no key
    std::string Type(const std::string& text);
    void ReleaseAll();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd::input
