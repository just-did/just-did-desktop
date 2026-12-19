#pragma once

#include <QString>
#include <QStringList>
#include <QList>
#include <algorithm>

inline bool isVirtualLanAdapterName(const QString &displayName, const QString &name)
{
    static const QStringList keywords = {
        "VMware", "VirtualBox", "Hyper-V", "vEthernet",
        "Docker", "WSL", "Virtual", "TAP", "Tunnel", "VPN",
        "TUN", "Wintun", "WireGuard", "Mihomo", "Clash", "sing-box",
        "ZeroTier", "Tailscale", "Bluetooth", "Loopback"
    };
    for (const auto &kw : keywords) {
        if (displayName.contains(kw, Qt::CaseInsensitive) ||
            name.contains(kw, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

struct NetworkAddressCandidate {
    QString address;
    QString interfaceName;
    bool physical = false;
    bool privateAddress = false;
    bool tunnel = false;
};

inline QString selectLanAddress(QList<NetworkAddressCandidate> candidates)
{
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [](const NetworkAddressCandidate &candidate) {
                                        return candidate.tunnel || candidate.address.isEmpty();
                                    }),
                     candidates.end());
    std::sort(candidates.begin(), candidates.end(),
              [](const NetworkAddressCandidate &a, const NetworkAddressCandidate &b) {
        const int aScore = (a.privateAddress ? 100 : 0) + (a.physical ? 50 : 0);
        const int bScore = (b.privateAddress ? 100 : 0) + (b.physical ? 50 : 0);
        if (aScore != bScore) return aScore > bScore;
        if (a.interfaceName != b.interfaceName) return a.interfaceName < b.interfaceName;
        return a.address < b.address;
    });
    return candidates.isEmpty() ? QStringLiteral("127.0.0.1") : candidates.first().address;
}

// Migration must not create a QR for loopback, tunnel-only or non-LAN connections.
inline QString selectMigrationLanAddress(QList<NetworkAddressCandidate> candidates)
{
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [](const NetworkAddressCandidate &candidate) {
                                        return !candidate.physical || !candidate.privateAddress;
                                    }),
                     candidates.end());
    const QString selected = selectLanAddress(candidates);
    return selected == QStringLiteral("127.0.0.1") ? QString{} : selected;
}
