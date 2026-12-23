// platform/windows/accounts.cpp — local accounts, login sessions, battery.
//
// Accounts: the local SAM via NetUserEnum (level 3: name, full name, flags,
// RID). Windows has no passwd home/shell; the home is the account's PROFILE
// directory from the ProfileList registry key (empty until first logon), and
// "can log in" means not disabled. Domain/AAD accounts aren't enumerable
// locally without a directory query, so they appear through their SESSIONS
// and process ownership, not this list — the same split the UI already
// handles for LDAP users on Linux.
//
// Sessions: Remote Desktop Services' session list (console + RDP), the
// Windows analogue of logind/utmp. Session 0 (services) and the RDP listener
// have no user and are skipped.
//
// Disk-per-user: no quota API answers it cheaply, so — exactly like macOS —
// only the budgeted background home scanner can (home_scan.hpp's Windows
// walk), and only for homes under <drive>:\Users.

#include "win_util.hpp"

#include <lm.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>

namespace rockbottom {

namespace {

std::string profile_dir_of(const wchar_t* account) {
    BYTE sidbuf[SECURITY_MAX_SID_SIZE];
    DWORD sidlen = sizeof sidbuf;
    wchar_t dom[256];
    DWORD domlen = 256;
    SID_NAME_USE use;
    if (!::LookupAccountNameW(nullptr, account, sidbuf, &sidlen, dom, &domlen, &use)) return {};
    LPWSTR sidstr = nullptr;
    if (!::ConvertSidToStringSidW(sidbuf, &sidstr)) return {};
    std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\";
    key += sidstr;
    ::LocalFree(sidstr);
    wchar_t path[MAX_PATH * 2];
    DWORD bytes = sizeof path;
    // RRF_RT_REG_EXPAND_SZ is expanded by RegGetValue (%SystemDrive% etc.).
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"ProfileImagePath",
                       RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, path, &bytes) != ERROR_SUCCESS)
        return {};
    return win::narrow(path);
}

std::string session_string(DWORD id, WTS_INFO_CLASS cls) {
    LPWSTR buf = nullptr;
    DWORD bytes = 0;
    if (!::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, id, cls, &buf, &bytes) || !buf)
        return {};
    std::string s = win::narrow(buf);
    ::WTSFreeMemory(buf);
    return s;
}

}  // namespace

void Sampler::sample_accounts(std::vector<UserAccount>& accounts,
                              std::vector<LoginSession>& sessions) {
    accounts.clear();
    sessions.clear();

    DWORD resume = 0;
    NET_API_STATUS st;
    do {
        USER_INFO_3* ui = nullptr;
        DWORD read = 0, total = 0;
        st = ::NetUserEnum(nullptr, 3, FILTER_NORMAL_ACCOUNT, reinterpret_cast<LPBYTE*>(&ui),
                           MAX_PREFERRED_LENGTH, &read, &total, &resume);
        if ((st == NERR_Success || st == ERROR_MORE_DATA) && ui) {
            for (DWORD i = 0; i < read; ++i) {
                const USER_INFO_3& u = ui[i];
                UserAccount a;
                a.name  = sys::sanitize_display(win::narrow(u.usri3_name));
                if (a.name.empty()) continue;
                a.uid   = u.usri3_user_id;            // the account's RID
                a.gid   = u.usri3_primary_group_id;
                a.gecos = sys::sanitize_display(win::narrow(u.usri3_full_name));
                if (a.gecos.empty()) a.gecos = sys::sanitize_display(win::narrow(u.usri3_comment));
                a.home  = profile_dir_of(u.usri3_name);
                a.can_login = !(u.usri3_flags & UF_ACCOUNTDISABLE);
                // RIDs below 1000 are the built-ins (Administrator 500, Guest
                // 501, DefaultAccount 503, WDAGUtilityAccount 504); people get
                // 1000+, the same convention as Linux uids.
                a.system = a.uid < 1000;
                accounts.push_back(std::move(a));
            }
        }
        if (ui) ::NetApiBufferFree(ui);
    } while (st == ERROR_MORE_DATA);

    WTS_SESSION_INFOW* si = nullptr;
    DWORD n = 0;
    if (::WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &si, &n) && si) {
        for (DWORD i = 0; i < n; ++i) {
            const WTS_SESSION_INFOW& s = si[i];
            if (s.State != WTSActive && s.State != WTSDisconnected) continue;
            LoginSession ls;
            ls.user = sys::sanitize_display(session_string(s.SessionId, WTSUserName));
            if (ls.user.empty()) continue;
            ls.id = std::to_string(s.SessionId);
            ls.tty = sys::sanitize_display(win::narrow(s.pWinStationName));
            ls.active = s.State == WTSActive;
            const std::string station = ls.tty;
            ls.type = station.rfind("RDP", 0) == 0 ? "rdp" : station == "Console" ? "console" : "unspecified";
            if (ls.type == "rdp") ls.remote = sys::sanitize_display(session_string(s.SessionId, WTSClientName));
            WTSINFOW* info = nullptr;
            DWORD bytes = 0;
            if (::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, s.SessionId, WTSSessionInfo,
                                              reinterpret_cast<LPWSTR*>(&info), &bytes) && info) {
                ls.login_at = win::filetime_to_unix(static_cast<std::uint64_t>(info->LogonTime.QuadPart));
                ::WTSFreeMemory(info);
            }
            sessions.push_back(std::move(ls));
        }
        ::WTSFreeMemory(si);
    }
    std::sort(sessions.begin(), sessions.end(), [](const LoginSession& a, const LoginSession& b) {
        if (a.user != b.user) return a.user < b.user;
        return a.id < b.id;
    });

    {
        std::lock_guard<std::mutex> lk(home_scan_mu_);
        for (UserAccount& a : accounts) {
            auto it = home_scan_.find(a.name);
            if (it == home_scan_.end()) continue;
            a.disk_bytes   = it->second.bytes;
            a.disk_files   = it->second.files;
            a.disk_known   = true;
            a.disk_partial = !it->second.complete;
            a.disk_source  = DiskSource::Scan;
        }
    }
    std::sort(accounts.begin(), accounts.end(), [](const UserAccount& a, const UserAccount& b) {
        if (a.system != b.system) return !a.system;
        return a.name < b.name;
    });
}

// GetSystemPowerStatus: the same source as the taskbar battery flyout.
// BatteryFlag 128 = no system battery; 255 / percent 255 = unknown.
void Sampler::sample_battery(Battery& b) {
    SYSTEM_POWER_STATUS ps{};
    if (!::GetSystemPowerStatus(&ps)) return;
    if (ps.BatteryFlag == 128 || ps.BatteryFlag == 255 || ps.BatteryLifePercent == 255) return;
    b.present = true;
    b.percent = ps.BatteryLifePercent;
    b.plug = ps.ACLineStatus == 1 ? "AC" : "";
    b.charging = (ps.BatteryFlag & 8) != 0 || (ps.ACLineStatus == 1 && ps.BatteryLifePercent >= 100);
    if (ps.ACLineStatus != 1 && ps.BatteryLifeTime != static_cast<DWORD>(-1))
        b.minutes_left = static_cast<int>(ps.BatteryLifeTime / 60);
}

}  // namespace rockbottom
