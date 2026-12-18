#include "session/environment.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hd {

// What the agent should know about this computer: system, desktop, default web browser. The model otherwise
// guesses (seen: Cmd+Space and "firefox" on a Linux desktop with Chromium).
std::string DescribeComputer() {
    auto read_value = [](const std::string& path, const std::string& key) {
        std::ifstream f(path);
        std::string l;
        while (std::getline(f, l))
            if (l.rfind(key + "=", 0) == 0) {
                std::string v = l.substr(key.size() + 1);
                if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
                return v;
            }
        return std::string();
    };
    std::string os = read_value("/etc/os-release", "PRETTY_NAME");
    std::string env = "The computer runs " + (os.empty() ? std::string("Linux") : os);
    const char* desk = std::getenv("XDG_CURRENT_DESKTOP");
    const char* type = std::getenv("XDG_SESSION_TYPE");
    if (desk && *desk) {
        std::string d = desk;
        d = d.substr(0, d.find(':'));  // "labwc:wlroots" -> "labwc"
        env += " with the " + d + " desktop";
        if (type && *type) env += std::string(" (") + type + ")";
    }
    // Alt+F4 closes the focused window on GNOME, KDE, Xfce and labwc alike (seen: the model clicking the
    // maximise button beside a 10-pixel close button and declaring the window closed)
    env += ". It is Linux: keyboard shortcuts use Ctrl, not Cmd. Alt+F4 closes the focused window.";
    // the default browser's name, from its desktop entry
    std::string id;
    if (FILE* p = popen("xdg-settings get default-web-browser 2>/dev/null", "r")) {
        char buf[256] = {};
        if (std::fgets(buf, sizeof(buf), p)) id = buf;
        pclose(p);
    }
    while (!id.empty() && (id.back() == '\n' || id.back() == ' ')) id.pop_back();
    const char* home = std::getenv("HOME");
    const std::vector<std::string> app_dirs = {std::string(home ? home : "") + "/.local/share/applications",
                                               "/usr/local/share/applications", "/usr/share/applications"};
    // a desktop entry's name and the command that starts it ("" if not found)
    auto entry = [&](const std::string& desktop_id, std::string* cmd) {
        if (desktop_id.empty() || desktop_id.find('/') != std::string::npos) return std::string();
        for (const auto& dir : app_dirs) {
            const std::string name = read_value(dir + "/" + desktop_id, "Name");
            if (name.empty()) continue;
            std::string exec = read_value(dir + "/" + desktop_id, "Exec");
            *cmd = exec.substr(0, exec.find(' '));
            if (const auto sl = cmd->rfind('/'); sl != std::string::npos) *cmd = cmd->substr(sl + 1);
            return name;
        }
        return std::string();
    };
    auto first_line = [](const std::string& command) {
        std::string out;
        if (FILE* p = popen(command.c_str(), "r")) {
            char buf[512] = {};
            if (std::fgets(buf, sizeof(buf), p)) out = buf;
            pclose(p);
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
        return out;
    };
    std::string cmd;
    if (const auto name = entry(id, &cmd); !name.empty())
        env += " The web browser is " + name + (cmd.empty() ? "" : " (" + cmd + ")") + ".";
    // the other everyday apps (seen: the model starting gedit, which was not installed): the defaults for text
    // files and folders, the terminal, and an app called "Text Editor" if that is another one
    std::vector<std::string> apps;
    auto add = [&](const std::string& role, const std::string& desktop_id) {
        std::string c;
        const auto name = entry(desktop_id, &c);
        if (name.empty()) return;
        const std::string item = role + ": " + name + (c.empty() ? "" : " (" + c + ")");
        if (std::find(apps.begin(), apps.end(), item) == apps.end()) apps.push_back(item);
    };
    add("text files open in", first_line("xdg-mime query default text/plain 2>/dev/null"));
    add("file manager", first_line("xdg-mime query default inode/directory 2>/dev/null"));
    if (const auto term = first_line("readlink -f /etc/alternatives/x-terminal-emulator 2>/dev/null"); !term.empty()) {
        const std::string t = term.substr(term.rfind('/') + 1);
        std::string c;
        if (!entry(t + ".desktop", &c).empty()) add("terminal", t + ".desktop");
        else apps.push_back("terminal: " + t);
    }
    for (const auto& dir : app_dirs) {  // the app the menu calls "Text Editor"
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (e.path().extension() != ".desktop") continue;
            if (read_value(e.path().string(), "GenericName") == "Text Editor" &&
                read_value(e.path().string(), "NoDisplay") != "true" &&
                read_value(e.path().string(), "Terminal") != "true")  // not vim and the like
                add("text editor", e.path().filename().string());
        }
    }
    if (!apps.empty()) {
        env += " Installed apps (command in brackets): ";
        for (size_t i = 0; i < apps.size(); ++i) env += (i ? "; " : "") + apps[i];
        env += ".";
    }
    if (env.size() > 590) env = env.substr(0, 590);
    return env;
}

}  // namespace hd
