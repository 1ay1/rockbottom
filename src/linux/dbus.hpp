#pragma once
// linux/dbus.hpp — enough D-Bus to be a good citizen of a Linux desktop: the
// tray icon, its menu, and the system's dark mode all live on the session bus.
//
// It speaks the wire protocol itself, over the bus's socket. The published rb
// is a static binary, which can load no libdbus, and what is needed is small:
// strings and numbers, arrays, dictionaries and variants. No file descriptors.
//
// A Bus belongs to the thread that uses it.

#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace rockbottom::dbus {

/// Builds a message body. Every value is aligned to its own size, counted from
/// the start of the body.
class Writer {
public:
    std::string out;

    void pad(std::size_t to) { while (out.size() % to) out += '\0'; }
    template <class T> requires std::is_arithmetic_v<T>
    void raw(T v) {
        pad(sizeof v);
        char b[sizeof v];
        std::memcpy(b, &v, sizeof v);
        out.append(b, sizeof v);
    }
    void byte(std::uint8_t v) { out += static_cast<char>(v); }
    void u32(std::uint32_t v) { raw(v); }
    void i32(std::int32_t v) { raw(v); }
    void boolean(bool v) { raw(std::uint32_t{v}); }
    void str(std::string_view s) { u32(static_cast<std::uint32_t>(s.size())); out += s; out += '\0'; }
    void sig(std::string_view s) { byte(static_cast<std::uint8_t>(s.size())); out += s; out += '\0'; }

    /// An array of things aligned to `align` (8 for structs and dictionary
    /// entries); `fill` writes them.
    template <class F>
    void array(std::size_t align, F fill) {
        u32(0);
        const std::size_t len_at = out.size() - 4;
        pad(align);   // not part of the length
        const std::size_t from = out.size();
        fill();
        const auto len = static_cast<std::uint32_t>(out.size() - from);
        std::memcpy(out.data() + len_at, &len, sizeof len);
    }
    void bytes(std::string_view b) { u32(static_cast<std::uint32_t>(b.size())); out += b; }

    void v_str(std::string_view s) { sig("s"); str(s); }
    void v_path(std::string_view s) { sig("o"); str(s); }
    void v_u32(std::uint32_t v) { sig("u"); u32(v); }
    void v_i32(std::int32_t v) { sig("i"); i32(v); }
    void v_bool(bool v) { sig("b"); boolean(v); }

    /// One entry of an a{sv}; `value` writes the variant.
    template <class F>
    void entry(std::string_view key, F value) { pad(8); str(key); value(); }
};

/// Reads a message body. Whatever doesn't fit reads as zero or empty and leaves
/// ok() false: the other end is another program.
class Reader {
public:
    explicit Reader(std::string_view b) : in_(b) {}
    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] bool done() const { return !ok_ || at_ >= in_.size(); }
    [[nodiscard]] std::size_t at() const { return at_; }

    void pad(std::size_t to) { at_ = (at_ + to - 1) / to * to; if (at_ > in_.size()) fail(); }
    template <class T> requires std::is_arithmetic_v<T>
    T raw() {
        pad(sizeof(T));
        T v{};
        if (const auto b = take(sizeof v); ok_) std::memcpy(&v, b.data(), sizeof v);
        return v;
    }
    std::uint8_t  byte() { const auto b = take(1); return ok_ ? static_cast<std::uint8_t>(b[0]) : std::uint8_t{0}; }
    std::uint32_t u32() { return raw<std::uint32_t>(); }
    std::int32_t  i32() { return raw<std::int32_t>(); }
    bool          boolean() { return u32() != 0; }
    std::string   str() { const auto n = u32(); return text(n); }
    std::string   sig() { const auto n = byte(); return text(n); }

    /// Calls `each` for every element; it must read exactly one.
    template <class F>
    void array(std::size_t align, F each) {
        const std::size_t n = u32();
        pad(align);
        if (!ok_ || n > in_.size() - at_) return fail();
        const std::size_t end = at_ + n;
        while (ok_ && at_ < end) {
            const std::size_t was = at_;
            each();
            if (at_ == was) return fail();
        }
        if (at_ != end) fail();
    }
    /// Passes over one value of the type `s` starts with, and takes it off `s`.
    void skip(std::string_view& s, int depth = 0);
    /// The number or truth inside a variant, however many variants deep.
    std::optional<std::uint32_t> number_in_variant();

private:
    void fail() { ok_ = false; at_ = in_.size(); }
    std::string_view take(std::size_t n) {
        if (!ok_ || n > in_.size() - at_) { fail(); return {}; }
        const auto b = in_.substr(at_, n);
        at_ += n;
        return b;
    }
    std::string text(std::size_t n) { std::string s(take(n)); (void)take(1); return s; }

    std::string_view in_;
    std::size_t      at_ = 0;
    bool             ok_ = true;
};

struct Message {
    enum Type : std::uint8_t { Call = 1, Return = 2, Error = 3, Signal = 4 };
    Type          type = Call;
    bool          wants_reply = true;
    std::uint32_t serial = 0, reply_to = 0;
    std::string   path, interface, member, error, destination, sender, signature, body;

    [[nodiscard]] bool is(std::string_view i, std::string_view m) const { return interface == i && member == m; }
};

/// The bytes of a message, and back. parse() answers how many bytes it took: 0
/// for "not all of it is here yet", nothing for something that isn't D-Bus.
[[nodiscard]] std::string                pack(const Message& m);
[[nodiscard]] std::optional<std::size_t> parse(std::string_view bytes, Message& m);

class Bus {
public:
    Bus() = default;
    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;
    ~Bus() { close(); }

    /// Join the session bus. Never starts one.
    bool open();
    void close();
    [[nodiscard]] bool alive() const { return fd_ >= 0; }
    [[nodiscard]] int  fd() const { return fd_; }
    [[nodiscard]] const std::string& name() const { return name_; }   // ":1.42"

    std::uint32_t send(Message m);
    /// Send and wait for the answer; what else arrives meanwhile is kept for next().
    std::optional<Message> call(Message m, int timeout_ms = 1000);
    /// The next message, waiting at most that long for it.
    std::optional<Message> next(int timeout_ms);

    void reply(const Message& to, std::string signature = {}, std::string body = {});
    void refuse(const Message& to, std::string_view error, std::string_view why);
    void signal(std::string path, std::string interface, std::string member, std::string signature = {}, std::string body = {});
    void match(std::string_view rule);
    /// Take a well-known name; false if somebody has it.
    bool own(std::string_view name);

private:
    std::optional<Message> read(int timeout_ms);
    bool write_all(std::string_view b);

    int                 fd_ = -1;
    std::uint32_t       serial_ = 0;
    std::string         name_, in_;
    std::deque<Message> waiting_;
};

/// A method call to somebody, ready for a body.
[[nodiscard]] inline Message to(std::string destination, std::string path, std::string interface, std::string member) {
    Message m;
    m.destination = std::move(destination);
    m.path = std::move(path);
    m.interface = std::move(interface);
    m.member = std::move(member);
    return m;
}

}  // namespace rockbottom::dbus
