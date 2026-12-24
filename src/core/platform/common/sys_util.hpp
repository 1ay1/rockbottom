// platform/common/sys_util.hpp — OS-agnostic helpers shared by every backend.
//
// Nothing here touches a platform-specific API: string trimming, a ring-buffer
// push, uid→name resolution (POSIX), and a generic file slurp usable on any
// OS that exposes text files. Backend-specific readers (Linux /proc parsing,
// macOS sysctl/mach) live in their own platform directories and may build on
// top of these.

#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

// The platform decision is maya's (re-exported from its runtime); rb never
// reads a compiler's raw target macro to pick an OS.
#include <maya/platform/detect.hpp>

#if !MAYA_PLATFORM_WIN32
#include <fcntl.h>
#include <unistd.h>
#include <pwd.h>      // getpwuid_r / struct passwd (macOS resolver)
#endif
#if MAYA_OS_LINUX
// The Linux-only getent fallback spawns a helper directly (no shell) and
// reaps it; see user_of() for why popen() is not acceptable here.
#include <spawn.h>
#include <sys/wait.h>
#endif

namespace rockbottom::sys {

#if !MAYA_PLATFORM_WIN32
// Read an entire (small, virtual) file into `out`, REUSING its capacity. This
// is the hot path: sample_procs() reads /proc/<pid>/{stat,statm,io,cmdline}
// for hundreds of pids every tick, and the old std::ifstream + std::stringstream
// slurp allocated a stream buffer + a result string PER read (~2000 heap
// allocations/tick at 400 pids) and dragged in locale/sentry machinery for
// what is a raw byte copy. Here: one open()/read() loop straight into the
// caller's buffer, which after the first pid is already big enough for every
// /proc node, so steady-state allocations are ZERO. Returns false + clears
// `out` on failure (file gone / permission). procfs files report size 0 via
// stat, so we can't pre-size from st_size — read in chunks until EOF.
//
// Robustness: every /proc node we read is a few KB, but a caller could aim
// this at a regular file (or a pathological/growing sysfs node). Cap the read
// at kMaxSlurp so a bad path can never balloon the sampler's memory or spin
// forever — we return what we got (still `true`; the parsers all tolerate a
// truncated tail) rather than allocating without bound. EINTR is retried;
// EAGAIN too, in case a caller ever hands us a non-blocking fd.
inline bool slurp_into(const char* path, std::string& out) {
    constexpr std::size_t kMaxSlurp = 8u << 20;   // 8 MiB hard ceiling
    out.clear();
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[4096];
    bool ok = true;
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n > 0) {
            out.append(buf, static_cast<std::size_t>(n));
            if (out.size() >= kMaxSlurp) break;   // refuse to grow without bound
            continue;
        }
        if (n == 0) break;                        // EOF
        if (errno == EINTR || errno == EAGAIN) continue;
        ok = false;
        break;
    }
    // Retry close across EINTR; on most platforms the fd is already gone after
    // EINTR, but the retry is harmless and correct where it isn't.
    while (::close(fd) != 0 && errno == EINTR) {}
    if (!ok) { out.clear(); return false; }
    return true;
}
#else
// Windows has no procfs/sysfs, so nothing hot reads files here; this exists so
// shared callers that slurp a small regular file still compile. Same contract:
// capped, false + empty on failure.
inline bool slurp_into(const char* path, std::string& out) {
    constexpr std::size_t kMaxSlurp = 8u << 20;
    out.clear();
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    char buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        out.append(buf, n);
        if (out.size() >= kMaxSlurp) break;
    }
    const bool ok = !std::ferror(f);
    std::fclose(f);
    if (!ok) out.clear();
    return ok;
}
#endif

// Read an entire (small, virtual) file into a fresh string. Empty on failure.
// Convenience wrapper over slurp_into for cold callers that don't keep a
// reusable buffer; the hot per-process loop should call slurp_into directly.
inline std::string slurp(const char* path) {
    std::string s;
    slurp_into(path, s);
    return s;
}
inline std::string slurp(const std::string& path) { return slurp(path.c_str()); }

#if !MAYA_PLATFORM_WIN32

// Files kept open and re-read with pread at offset 0. A sysfs attribute
// regenerates its value on every read from offset 0, so this skips the
// open/close pair per sample. Past `budget` open fds a path is opened per
// read instead, so a huge machine can't eat the fd limit.
class FdList {
public:
    explicit FdList(std::size_t budget = 128) : budget_(budget) {}
    FdList(const FdList&) = delete;
    FdList& operator=(const FdList&) = delete;
    ~FdList() { reset(); }

    void reset() {
        for (const Entry& e : files_) if (e.fd >= 0) ::close(e.fd);
        files_.clear();
        open_ = 0;
    }
    void open(const std::string& path) {
        Entry e{-1, path};
        if (open_ < budget_) {
            e.fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (e.fd >= 0) { ++open_; e.path.clear(); }
        }
        files_.push_back(std::move(e));
    }
    std::size_t size() const { return files_.size(); }

    // Read file i into buf (NUL-terminated). Returns bytes read, or -1.
    template <std::size_t N>
    ssize_t read(std::size_t i, char (&buf)[N]) const {
        buf[0] = '\0';
        if (i >= files_.size()) return -1;
        const Entry& e = files_[i];
        int fd = e.fd;
        if (fd < 0) {
            if (e.path.empty()) return -1;
            fd = ::open(e.path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return -1;
        }
        ssize_t n;
        do { n = ::pread(fd, buf, N - 1, 0); } while (n < 0 && errno == EINTR);
        if (fd != e.fd) ::close(fd);
        buf[n > 0 ? n : 0] = '\0';
        return n;
    }

private:
    struct Entry { int fd; std::string path; };   // path kept only when not open
    std::vector<Entry> files_;
    std::size_t budget_, open_ = 0;
};
#endif  // !MAYA_PLATFORM_WIN32 (FdList: sysfs attributes re-read with pread)

#if !MAYA_PLATFORM_WIN32
// One procfs or sysfs file, kept open and read whole from its start at every
// sample. The kernel writes its text anew at offset 0, so that is a pread with
// no path to look up and no descriptor to make, into a buffer that already
// fits. `chunked`: the kernel hands it out a page at a time (the tables with a
// row per device or socket), so it is read until there is no more; the others
// come whole, and one read is all of it.
class KeptFile {
public:
    explicit KeptFile(std::string path, bool chunked = false) : path_(std::move(path)), chunked_(chunked) {}
    KeptFile(const KeptFile&) = delete;
    KeptFile& operator=(const KeptFile&) = delete;
    ~KeptFile() { if (fd_ >= 0) ::close(fd_); }

    // False, and `out` empty, if it can't be read.
    bool read(std::string& out) {
        constexpr std::size_t kMost = 8u << 20;
        if (fd_ < 0) fd_ = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) { out.clear(); return false; }
        std::size_t have = 0, room = std::max<std::size_t>(out.capacity(), 4096);
        for (;;) {
            ssize_t n = -1;
            out.resize_and_overwrite(room, [&](char* p, std::size_t cap) {
                do { n = ::pread(fd_, p + have, cap - have, static_cast<off_t>(have)); } while (n < 0 && errno == EINTR);
                return have + (n > 0 ? static_cast<std::size_t>(n) : 0);
            });
            if (n < 0) {   // the file went away under the descriptor
                ::close(fd_);
                fd_ = -1;
                out.clear();
                return false;
            }
            have = out.size();
            if (n == 0 || have >= kMost) return true;
            if (have < room && !chunked_) return true;
            if (have == room) room *= 2;   // full: there may be more
        }
    }

private:
    std::string path_;
    int fd_ = -1;
    bool chunked_;
};
#endif

// The number that follows `key` where `key` begins a line of `text`
// ("MemTotal:   16 kB", "pgfault 123"). False if there is no such line.
inline bool line_value(std::string_view text, std::string_view key, std::uint64_t& out) {
    for (std::size_t at = 0; (at = text.find(key, at)) != std::string_view::npos; at += key.size()) {
        if (at != 0 && text[at - 1] != '\n') continue;
        std::size_t i = at + key.size();
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i >= text.size() || text[i] < '0' || text[i] > '9') return false;
        std::uint64_t v = 0;
        for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) v = v * 10 + static_cast<std::uint64_t>(text[i] - '0');
        out = v;
        return true;
    }
    return false;
}

// The unsigned numbers of a line, as many as `to` holds; how many were there.
// What isn't a digit parts them, so "00:1a" is two.
template <std::size_t N>
inline int line_numbers(std::string_view line, std::array<std::uint64_t, N>& to) {
    int n = 0;
    for (std::size_t i = 0; i < line.size() && n < static_cast<int>(N);) {
        if (line[i] < '0' || line[i] > '9') { ++i; continue; }
        std::uint64_t v = 0;
        for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i) v = v * 10 + static_cast<std::uint64_t>(line[i] - '0');
        to[static_cast<std::size_t>(n++)] = v;
    }
    return n;
}

inline std::string first_line(const std::string& s) {
    auto nl = s.find('\n');
    return nl == std::string::npos ? s : s.substr(0, nl);
}

inline std::string trim(std::string s) {
    auto a = s.find_first_not_of(" \t\r\n");
    auto b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string{} : s.substr(a, b - a + 1);
}

// Kernels cut a process name short (15 bytes on Linux, 31 on macOS). Where the
// executable's own file name goes on from there, that is the whole name; where
// it doesn't, the process named itself, and the short name stands.
inline std::string whole_name(std::string name, std::string_view exe) {
    if (const auto slash = exe.rfind('/'); slash != std::string_view::npos) exe.remove_prefix(slash + 1);
    return !name.empty() && exe.size() > name.size() && exe.starts_with(name) ? std::string(exe) : name;
}

// Make an UNTRUSTED string safe to draw to a terminal. Process names
// (/proc/<pid>/comm, settable via prctl(PR_SET_NAME)) and command lines
// (/proc/<pid>/cmdline) are fully attacker-controlled: a hostile or
// compromised process can put raw terminal-control bytes in them, and when a
// monitor renders those bytes the terminal EMULATOR interprets them — the
// classic "process-name escape injection" (cf. historical htop/top/less
// CVEs). Impact ranges from garbling the display and moving the cursor to,
// on terminals honoring OSC, tampering with the window title or clipboard.
//
// The renderer (maya) now drops these too — maya::unicode::is_control() strips
// C0, DEL and the C1 block U+0080-U+009F (CSI 0x9b / OSC 0x9d / DCS / ST) in
// Canvas::write_text. We STILL sanitize here on purpose, as defense in depth:
// (1) we don't want to depend on a pinned submodule staying patched; (2) the
// cleaned string is what flows through rockbottom's OWN filtering, sorting,
// caching and clipping long before it reaches the renderer, so it must be safe
// at the data boundary, not just at the final draw. (Historically maya passed
// 0x7f + C1 through, which is how this was found.)
//
// This is UTF-8 STRUCTURAL, not a byte scan: a naive "replace bytes in
// 0x80-0x9f" corrupts legitimate multi-byte characters (e.g. the emoji U+1F680
// is F0 9F 9A 80 — three of its continuation bytes fall in that range). We
// decode codepoint by codepoint and replace only: C0 controls, DEL, the C1
// block U+0080-U+009F, and any byte that is not part of a well-formed UTF-8
// sequence (a lone continuation byte or a truncated/overlong lead is itself a
// way to smuggle a control byte past a lazy filter). Valid printable UTF-8 —
// accents, CJK, emoji — is preserved verbatim.
inline std::string sanitize_display(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    const std::size_t n = in.size();
    std::size_t i = 0;
    auto cont = [&](std::size_t k) {
        return k < n && (static_cast<unsigned char>(in[k]) & 0xC0) == 0x80;
    };
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        char32_t cp;
        std::size_t len;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0 && cont(i + 1)) {
            cp = (static_cast<char32_t>(c & 0x1F) << 6)
               |  (static_cast<char32_t>(in[i + 1]) & 0x3F);
            len = 2;
            if (cp < 0x80) { out += '?'; i += 2; continue; }   // overlong → reject
        }
        else if ((c & 0xF0) == 0xE0 && cont(i + 1) && cont(i + 2)) {
            cp = (static_cast<char32_t>(c & 0x0F) << 12)
               | ((static_cast<char32_t>(in[i + 1]) & 0x3F) << 6)
               |  (static_cast<char32_t>(in[i + 2]) & 0x3F);
            len = 3;
        }
        else if ((c & 0xF8) == 0xF0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) {
            cp = (static_cast<char32_t>(c & 0x07) << 18)
               | ((static_cast<char32_t>(in[i + 1]) & 0x3F) << 12)
               | ((static_cast<char32_t>(in[i + 2]) & 0x3F) << 6)
               |  (static_cast<char32_t>(in[i + 3]) & 0x3F);
            len = 4;
        }
        else { out += '?'; ++i; continue; }   // lone continuation / malformed lead

        // Reject control codepoints: C0, DEL, and the C1 block.
        if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f)) {
            out += '?';
        } else {
            out.append(in, i, len);   // copy the original valid bytes verbatim
        }
        i += len;
    }
    return out;
}

// How many places a push fills. The places are a refresh apart, so a sample
// that speaks for longer than one is kept as often as it stands for: set by
// Sampler::sample() on the thread that collects.
inline thread_local int hist_times = 1;

// Push a sample onto a fixed ring buffer, keeping the newest values
// left-packed (index 0 = oldest kept). `len` grows until it saturates at N.
template <std::size_t N>
inline void push_hist(std::array<float, N>& ring, int& len, float v) {
    const std::size_t n = std::clamp<std::size_t>(static_cast<std::size_t>(hist_times), 1, N);
    const std::size_t had = static_cast<std::size_t>(len), kept = std::min(had, N - n);
    std::move(ring.begin() + static_cast<std::ptrdiff_t>(had - kept), ring.begin() + static_cast<std::ptrdiff_t>(had), ring.begin());
    std::fill_n(ring.begin() + static_cast<std::ptrdiff_t>(kept), n, v);
    len = static_cast<int>(kept + n);
}

// Push a sample onto TWO parallel rings that share one length counter (e.g.
// rx+tx, read+write). Advancing them together keeps the two series index-
// aligned; doing it as two separate hand-shifts injects a stale zero into the
// second ring during the growth phase (the shift reads an index the first
// push already vacated). One counter, one shift, both newest at len-1.
template <std::size_t N>
inline void push_hist2(std::array<float, N>& a, std::array<float, N>& b,
                       int& len, float va, float vb) {
    int lb = len;
    push_hist(a, len, va);
    push_hist(b, lb, vb);
}

// uid → login name.
//
// The right resolver depends on how `rb` is linked, which depends on the OS.
//
// macOS: getpwuid_r is the ONLY correct answer. The login user (uid 501+) is
// a Directory Services account that never appears in /etc/passwd — and there
// is no `getent`. rb is not statically linked here, so getpwuid_r safely goes
// through Open Directory and resolves every real account. Parsing /etc/passwd
// would miss the interactive user entirely and then fork a doomed shell per
// uid; at bench cadence (dozens of uids per tick) that fork storm wedges the
// process. So on Apple we call getpwuid_r and stop.
//
// Linux STATIC-LINKING HAZARD, and the reason this is not a one-line getpwuid
// call there. `rb` ships as a fully static binary so it runs on any Linux
// regardless of the host's glibc version. But glibc resolves users through
// NSS, which dlopen()s libnss_* at runtime — and a static binary has no
// dynamic loader, so getpwuid() can only ever see /etc/passwd, and on some
// glibc builds even *calling* it from a static binary segfaults. On an
// LDAP/AD/SSSD host (where every interactive account is a directory account
// and /etc/passwd holds only system users) a bare numeric uid is a silent
// legibility regression. So on Linux we parse /etc/passwd directly (no NSS,
// no dlopen, cannot segfault) and fall back to the system's own dynamically-
// linked `getent`, which loads the NSS stack we cannot and sees directory
// accounts. The uid→name result is cached by the caller (Sampler::uid_cache_),
// so getent costs at most one fork per distinct uid per run.
//
// Returns the uid as a decimal string if nothing can name it — an unresolvable
// uid is a real state (deleted account, unmapped container id), not an error.
//
// POSIX only: Windows identifies owners by SID, resolved in its own backend.
#if !MAYA_PLATFORM_WIN32
inline std::string user_of(uid_t uid) {
#if MAYA_PLATFORM_MACOS
    // Dynamically linked, Directory-Services-backed: getpwuid_r is safe and
    // complete. _r variant so this stays reentrant across sampler threads.
    struct passwd pw{};
    struct passwd* result = nullptr;
    char buf[1024];
    if (::getpwuid_r(uid, &pw, buf, sizeof buf, &result) == 0 && result &&
        pw.pw_name && pw.pw_name[0]) {
        return std::string(pw.pw_name);
    }
#else
    // 1) Parse /etc/passwd directly. No NSS, no dlopen, cannot segfault in a
    //    static binary. Line format: name:passwd:uid:gid:gecos:dir:shell
    if (std::FILE* pf = std::fopen("/etc/passwd", "r")) {
        char line[1024];
        std::string name;
        while (std::fgets(line, sizeof line, pf)) {
            const char* c1 = std::strchr(line, ':');
            if (!c1) continue;
            const char* c2 = std::strchr(c1 + 1, ':');   // after passwd field
            if (!c2) continue;
            unsigned long row = std::strtoul(c2 + 1, nullptr, 10);
            if (row == static_cast<unsigned long>(uid)) {
                name.assign(line, static_cast<std::size_t>(c1 - line));
                break;
            }
        }
        std::fclose(pf);
        if (!name.empty()) return name;
    }

    // 2) Directory accounts (LDAP/AD/SSSD) are not in /etc/passwd. Ask the
    //    system's own dynamically-linked getent, which loads the NSS stack
    //    safely in a normal process. Base install on every distro we target
    //    (glibc on Debian/Ubuntu/RHEL/SUSE, busybox on Alpine).
    //
    // SECURITY: this deliberately does NOT use popen(). popen() runs the
    // string through /bin/sh, which resolves `getent` against the inherited
    // PATH — and `rb` is routinely run under sudo. A writable directory
    // earlier in a preserved PATH would then be arbitrary code execution as
    // root, from a monitoring tool, triggered by nothing more than a process
    // owned by an unknown uid. Instead we posix_spawn a FIXED absolute path
    // with a fixed argv: no shell, no PATH search, no word-splitting, and the
    // uid can only ever arrive as a single argv element (it is a numeric type,
    // but the point is that even a hostile string could not become a command).
    // Both candidate paths are checked because Alpine/busybox puts it in /usr/bin
    // while some older distros ship /bin/getent.
    {
        char uid_arg[32];
        std::snprintf(uid_arg, sizeof uid_arg, "%lu",
                      static_cast<unsigned long>(uid));
        static const char* const kGetentPaths[] = {"/usr/bin/getent", "/bin/getent"};

        for (const char* exe : kGetentPaths) {
            if (::access(exe, X_OK) != 0) continue;

            int pipefd[2];
            if (::pipe(pipefd) != 0) break;

            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
            posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
            posix_spawn_file_actions_addclose(&fa, pipefd[0]);
            posix_spawn_file_actions_addclose(&fa, pipefd[1]);

            char* const argv[] = {const_cast<char*>(exe),
                                  const_cast<char*>("passwd"),
                                  uid_arg,
                                  nullptr};
            pid_t pid = 0;
            // Empty envp: getent needs no environment to do an NSS lookup, and
            // an inherited one only offers a loader-variable attack surface.
            char* const envp[] = {nullptr};
            const int rc = ::posix_spawn(&pid, exe, &fa, nullptr, argv, envp);
            posix_spawn_file_actions_destroy(&fa);
            ::close(pipefd[1]);
            if (rc != 0) { ::close(pipefd[0]); continue; }

            std::string outbuf;
            char buf[512];
            for (;;) {
                const ssize_t n = ::read(pipefd[0], buf, sizeof buf);
                if (n > 0) {
                    outbuf.append(buf, static_cast<std::size_t>(n));
                    // The name is field 1; one line is all we will ever need.
                    if (outbuf.size() > 4096) break;
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            ::close(pipefd[0]);
            int status = 0;
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

            // passwd format: name:passwd:uid:gid:gecos:dir:shell — take field 1.
            const std::size_t colon = outbuf.find(':');
            if (colon != std::string::npos && colon > 0)
                return outbuf.substr(0, colon);
        }
    }
#endif

    return std::to_string(uid);
}
#endif  // !MAYA_PLATFORM_WIN32

}  // namespace rockbottom::sys
