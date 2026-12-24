// linux/dbus.cpp — see dbus.hpp.

#include "dbus.hpp"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdlib>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace rockbottom::dbus {

namespace {

constexpr char kOrder = std::endian::native == std::endian::little ? 'l' : 'B';
constexpr std::size_t kMost = 16u << 20;   // nobody we talk to has more to say

using Clock = std::chrono::steady_clock;
int left(Clock::time_point until) {
    return static_cast<int>(std::max<std::int64_t>(0, std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()).count()));
}

/// The first type in a signature: "a{sv}" of "a{sv}i".
std::size_t first_type(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size() && s[i] == 'a') ++i;
    if (i >= s.size()) return 0;
    if (s[i] != '(' && s[i] != '{') return i + 1;
    for (int depth = 0; i < s.size(); ++i) {
        if (s[i] == '(' || s[i] == '{') ++depth;
        else if ((s[i] == ')' || s[i] == '}') && --depth == 0) return i + 1;
    }
    return 0;
}
std::size_t alignment(char t) {
    switch (t) {
        case 'y': case 'g': case 'v': return 1;
        case 'n': case 'q': return 2;
        case 'x': case 't': case 'd': case '(': case '{': return 8;
        default: return 4;
    }
}

int connect_to(std::string_view address) {
    // "unix:path=/run/user/1000/bus,guid=…;unix:abstract=…": the first that answers
    while (!address.empty()) {
        std::string_view one = address.substr(0, address.find(';'));
        address.remove_prefix(std::min(address.size(), one.size() + 1));
        if (!one.starts_with("unix:")) continue;
        one.remove_prefix(5);
        std::string path;
        bool abstract = false;
        while (!one.empty()) {
            const std::string_view kv = one.substr(0, one.find(','));
            one.remove_prefix(std::min(one.size(), kv.size() + 1));
            if (kv.starts_with("path=")) path = kv.substr(5);
            else if (kv.starts_with("abstract=")) { path = kv.substr(9); abstract = true; }
        }
        std::string plain;   // %xx escapes
        for (std::size_t i = 0; i < path.size(); ++i) {
            if (path[i] == '%' && i + 2 < path.size()) { plain += static_cast<char>(std::strtol(path.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
            else plain += path[i];
        }
        sockaddr_un at{};
        at.sun_family = AF_UNIX;
        if (plain.empty() || plain.size() + 1 >= sizeof at.sun_path) continue;
        std::memcpy(at.sun_path + (abstract ? 1 : 0), plain.data(), plain.size());
        const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + plain.size());
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&at), len) == 0) return fd;
        ::close(fd);
    }
    return -1;
}

}  // namespace

// ── reading ─────────────────────────────────────────────────────────────────

void Reader::skip(std::string_view& s, int depth) {
    const std::size_t n = first_type(s);
    if (n == 0 || depth > 32) return fail();
    std::string_view one = s.substr(0, n);
    s.remove_prefix(n);
    switch (one[0]) {
        case 'y': (void)byte(); break;
        case 'n': case 'q': (void)raw<std::uint16_t>(); break;
        case 'b': case 'i': case 'u': case 'h': (void)u32(); break;
        case 'x': case 't': case 'd': (void)raw<std::uint64_t>(); break;
        case 's': case 'o': (void)str(); break;
        case 'g': (void)sig(); break;
        case 'v': {
            const std::string inside = sig();
            std::string_view rest = inside;
            skip(rest, depth + 1);
            break;
        }
        case 'a': {
            const std::size_t len = u32();
            pad(alignment(one[1]));
            (void)take(len);
            break;
        }
        case '(': case '{': {
            pad(8);
            std::string_view inside = one.substr(1, one.size() - 2);
            while (ok_ && !inside.empty()) skip(inside, depth + 1);
            break;
        }
        default: fail();
    }
}

std::optional<std::uint32_t> Reader::number_in_variant() {
    for (int depth = 0; depth < 8 && ok_; ++depth) {
        const std::string s = sig();
        if (s == "v") continue;
        std::uint32_t v = 0;
        if (s == "u" || s == "b" || s == "i") v = u32();
        else if (s == "y") v = byte();
        else return std::nullopt;
        return ok_ ? std::optional(v) : std::nullopt;
    }
    return std::nullopt;
}

// ── messages ────────────────────────────────────────────────────────────────

std::string pack(const Message& m) {
    Writer w;
    w.byte(static_cast<std::uint8_t>(kOrder));
    w.byte(m.type);
    w.byte(m.wants_reply ? 0 : 1);
    w.byte(1);
    w.u32(static_cast<std::uint32_t>(m.body.size()));
    w.u32(m.serial);
    w.array(8, [&] {
        const auto text = [&](std::uint8_t code, const char* type, const std::string& v) {
            if (v.empty()) return;
            w.pad(8);
            w.byte(code);
            w.sig(type);
            if (*type == 'g') w.sig(v);
            else w.str(v);
        };
        text(1, "o", m.path);
        text(2, "s", m.interface);
        text(3, "s", m.member);
        text(4, "s", m.error);
        if (m.reply_to) { w.pad(8); w.byte(5); w.v_u32(m.reply_to); }
        text(6, "s", m.destination);
        text(8, "g", m.signature);
    });
    w.pad(8);
    return std::move(w.out) + m.body;
}

std::optional<std::size_t> parse(std::string_view b, Message& m) {
    if (b.size() < 16) return 0;
    if (b[0] != kOrder || b[3] != 1) return std::nullopt;   // the bus is on this machine
    std::uint32_t body = 0, fields = 0;
    std::memcpy(&body, b.data() + 4, 4);
    std::memcpy(&fields, b.data() + 12, 4);
    if (body > kMost || fields > kMost) return std::nullopt;
    const std::size_t head = (std::size_t{16} + fields + 7) / 8 * 8, all = head + body;
    if (b.size() < all) return 0;

    m = {};
    m.type = static_cast<Message::Type>(b[1]);
    m.wants_reply = !(b[2] & 1);
    std::memcpy(&m.serial, b.data() + 8, 4);
    Reader r(b.substr(0, std::size_t{16} + fields));
    (void)r.u32(); (void)r.u32(); (void)r.u32();
    r.array(8, [&] {
        r.pad(8);
        const int code = r.byte();
        const std::string type = r.sig();
        if (type == "s" || type == "o" || type == "g") {
            std::string v = type == "g" ? r.sig() : r.str();
            switch (code) {
                case 1: m.path = std::move(v); break;
                case 2: m.interface = std::move(v); break;
                case 3: m.member = std::move(v); break;
                case 4: m.error = std::move(v); break;
                case 6: m.destination = std::move(v); break;
                case 7: m.sender = std::move(v); break;
                case 8: m.signature = std::move(v); break;
                default: break;
            }
        } else if (type == "u") {
            const std::uint32_t v = r.u32();
            if (code == 5) m.reply_to = v;
        } else {
            std::string_view rest = type;
            r.skip(rest);
        }
    });
    if (!r.ok()) return std::nullopt;
    m.body = b.substr(head, body);
    return all;
}

// ── the connection ──────────────────────────────────────────────────────────

bool Bus::open() {
    close();
    if (const char* a = std::getenv("DBUS_SESSION_BUS_ADDRESS"); a && *a) fd_ = connect_to(a);
    else if (const char* dir = std::getenv("XDG_RUNTIME_DIR"); dir && *dir == '/') fd_ = connect_to("unix:path=" + std::string(dir) + "/bus");
    if (fd_ < 0) return false;

    // Who we are, in hex: the socket tells the bus the same.
    std::string hello("\0AUTH EXTERNAL ", 15);
    for (const char c : std::to_string(::geteuid())) { hello += '3'; hello += c; }
    if (!write_all(hello + "\r\n")) return false;
    const auto until = Clock::now() + std::chrono::seconds(1);
    std::string said;
    while (said.find("\r\n") == std::string::npos) {
        pollfd p{fd_, POLLIN, 0};
        char c[256];
        const ssize_t n = said.size() < 4096 && ::poll(&p, 1, left(until)) > 0 ? ::recv(fd_, c, sizeof c, 0) : 0;
        if (n <= 0) { close(); return false; }
        said.append(c, static_cast<std::size_t>(n));
    }
    if (!said.starts_with("OK ") || !write_all("BEGIN\r\n")) { close(); return false; }

    const auto me = call(to("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello"));
    if (!me || me->type != Message::Return) { close(); return false; }
    name_ = Reader(me->body).str();
    return true;
}

void Bus::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    in_.clear();
    waiting_.clear();
}

bool Bus::write_all(std::string_view b) {
    while (fd_ >= 0 && !b.empty()) {
        const ssize_t n = ::send(fd_, b.data(), b.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(); return false; }
        b.remove_prefix(static_cast<std::size_t>(n));
    }
    return fd_ >= 0;
}

std::uint32_t Bus::send(Message m) {
    m.serial = ++serial_;
    (void)write_all(pack(m));
    return m.serial;
}

std::optional<Message> Bus::read(int timeout_ms) {
    const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (fd_ >= 0) {
        Message m;
        const auto took = parse(in_, m);
        if (!took) { close(); return std::nullopt; }
        if (*took) { in_.erase(0, *took); return m; }
        pollfd p{fd_, POLLIN, 0};
        const int ready = ::poll(&p, 1, left(until));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) return std::nullopt;
        char b[16384];
        const ssize_t n = ::recv(fd_, b, sizeof b, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(); return std::nullopt; }
        in_.append(b, static_cast<std::size_t>(n));
    }
    return std::nullopt;
}

std::optional<Message> Bus::next(int timeout_ms) {
    if (!waiting_.empty()) {
        Message m = std::move(waiting_.front());
        waiting_.pop_front();
        return m;
    }
    return read(timeout_ms);
}

std::optional<Message> Bus::call(Message m, int timeout_ms) {
    const std::uint32_t serial = send(std::move(m));
    const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (auto got = read(left(until))) {
        if ((got->type == Message::Return || got->type == Message::Error) && got->reply_to == serial) return got;
        waiting_.push_back(std::move(*got));
    }
    return std::nullopt;
}

void Bus::reply(const Message& to, std::string signature, std::string body) {
    if (!to.wants_reply) return;
    Message m;
    m.type = Message::Return;
    m.wants_reply = false;
    m.reply_to = to.serial;
    m.destination = to.sender;
    m.signature = std::move(signature);
    m.body = std::move(body);
    (void)send(std::move(m));
}

void Bus::refuse(const Message& to, std::string_view error, std::string_view why) {
    if (!to.wants_reply) return;
    Message m;
    m.type = Message::Error;
    m.wants_reply = false;
    m.reply_to = to.serial;
    m.destination = to.sender;
    m.error = error;
    m.signature = "s";
    Writer w;
    w.str(why);
    m.body = std::move(w.out);
    (void)send(std::move(m));
}

void Bus::signal(std::string path, std::string interface, std::string member, std::string signature, std::string body) {
    Message m = to({}, std::move(path), std::move(interface), std::move(member));
    m.type = Message::Signal;
    m.wants_reply = false;
    m.signature = std::move(signature);
    m.body = std::move(body);
    (void)send(std::move(m));
}

void Bus::match(std::string_view rule) {
    Message m = to("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch");
    m.wants_reply = false;
    m.signature = "s";
    Writer w;
    w.str(rule);
    m.body = std::move(w.out);
    (void)send(std::move(m));
}

bool Bus::own(std::string_view name) {
    Message m = to("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
    m.signature = "su";
    Writer w;
    w.str(name);
    w.u32(4);   // don't queue for it
    m.body = std::move(w.out);
    const auto got = call(std::move(m));
    return got && got->type == Message::Return && Reader(got->body).u32() == 1;
}

}  // namespace rockbottom::dbus
