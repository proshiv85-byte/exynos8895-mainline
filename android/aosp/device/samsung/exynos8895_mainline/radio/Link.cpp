#include "Link.h"

#include <android-base/logging.h>
#include <android-base/unique_fd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <mutex>
#include <sstream>

namespace radio8895 {

using android::base::unique_fd;

static unique_fd open(bool imsd, int timeoutSec) {
    sockaddr_un a = {.sun_family = AF_UNIX};
    strlcpy(a.sun_path, imsd ? "/dev/radio8895/imsd.sock" : "/dev/radio8895/shannon.sock",
            sizeof(a.sun_path));
    unique_fd s(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    timeval t = {.tv_sec = timeoutSec};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    if (connect(s, (sockaddr*)&a, sizeof(a))) s.reset();
    return s;
}

static std::string ask(bool imsd, const std::string& command, int timeoutSec, const char* end) {
    unique_fd s = open(imsd, timeoutSec);
    const std::string line = command + "\n";
    if (!s.ok() || send(s, line.data(), line.size(), MSG_NOSIGNAL) != (ssize_t)line.size())
        return "error not running";
    std::string out;
    char b[4096];
    const size_t n = strlen(end);
    while (out.size() < n || out.compare(out.size() - n, n, end)) {
        ssize_t r = recv(s, b, sizeof(b), 0);
        if (r <= 0) return "error no answer";
        out.append(b, r);
    }
    out.resize(out.size() - n);
    return out;
}

std::string modem(const std::string& command, int timeoutSec) {
    return ask(false, command, timeoutSec, "\n.\n");
}

std::string ims(const std::string& command) {
    return ask(true, command, 5, "\n");
}

void watch(bool imsd, const std::function<void(const std::string&)>& line) {
    while (true) {
        unique_fd s = open(imsd, 0);
        if (s.ok() && send(s, "watch\n", 6, MSG_NOSIGNAL) == 6) {
            std::string buf;
            char b[1024];
            ssize_t r;
            while ((r = recv(s, b, sizeof(b), 0)) > 0) {
                buf.append(b, r);
                for (size_t p; (p = buf.find('\n')) != std::string::npos; buf.erase(0, p + 1))
                    if (p) line(buf.substr(0, p));
            }
            line("");
        }
        sleep(1);
    }
}

std::vector<std::string> split(const std::string& s) {
    std::istringstream in(s);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

bool failed(const std::string& a) {
    for (const char* p : {"error", "failed", "bad arguments", "unknown command"})
        if (a.starts_with(p)) return true;
    return false;
}

std::string percent(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || strchr("-._~", c)) out += c;
        else (out += '%') += {hex[c >> 4], hex[c & 15]};
    }
    return out;
}

std::string imei() {
    static std::mutex m;
    static std::string known;
    std::lock_guard l(m);
    if (known.empty())
        for (auto& w : split(modem("at AT+CGSN")))
            if (w.size() == 15 && w.find_first_not_of("0123456789") == std::string::npos) known = w;
    return known;
}

ImsStatus imsStatus() {
    // registered yes|no call none | out|in <state> <number>
    ImsStatus st;
    auto w = split(ims("status"));
    if (w.size() < 4 || w[0] != "registered") return st;
    st.registered = w[1] == "yes";
    if (w.size() >= 6) st.call = VoiceCall{w[3] == "out", w[4], w[5] == "-" ? "" : w[5], true};
    return st;
}

std::vector<VoiceCall> calls() {
    std::vector<VoiceCall> out;
    if (auto c = imsStatus().call) out.push_back(*c);
    std::istringstream in(modem("calls"));  // "<id> <in|out> <state> [<number>]"
    for (std::string l; std::getline(in, l);) {
        auto w = split(l);
        if (w.size() >= 3 && (w[1] == "in" || w[1] == "out"))
            out.push_back({w[1] == "out", w[2], w.size() > 3 ? w[3] : "", false});
    }
    return out;
}

}  // namespace radio8895
