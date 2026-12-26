#pragma once

#include <ifaddrs.h>

#if defined(__ANDROID__) && (__ANDROID_API__ < 24)
#include <cstdlib>
#include <cstring>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace openstation::ifaddrs_compat_detail {

struct CompatIfEntry {
    struct ifaddrs ifa;
    char name[IFNAMSIZ + 1];
    struct sockaddr_in addr;
    struct sockaddr_in mask;
    struct sockaddr_in broad;
};

} // namespace openstation::ifaddrs_compat_detail

inline void freeifaddrs(struct ifaddrs* ifa) {
    while (ifa != nullptr) {
        struct ifaddrs* next = ifa->ifa_next;
        std::free(ifa);
        ifa = next;
    }
}

inline int getifaddrs(struct ifaddrs** ifap) {
    if (!ifap) return -1;
    *ifap = nullptr;

    int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    struct ifreq reqs[32];
    std::memset(reqs, 0, sizeof(reqs));
    struct ifconf ifc {};
    ifc.ifc_len = sizeof(reqs);
    ifc.ifc_req = reqs;
    if (::ioctl(fd, SIOCGIFCONF, &ifc) < 0) {
        ::close(fd);
        return -1;
    }

    const int count = ifc.ifc_len / static_cast<int>(sizeof(struct ifreq));
    struct ifaddrs* head = nullptr;
    struct ifaddrs* tail = nullptr;

    for (int i = 0; i < count; ++i) {
        using openstation::ifaddrs_compat_detail::CompatIfEntry;
        auto* entry = static_cast<CompatIfEntry*>(std::calloc(1, sizeof(CompatIfEntry)));
        if (!entry) continue;

        std::strncpy(entry->name, reqs[i].ifr_name, IFNAMSIZ);
        entry->name[IFNAMSIZ] = '\0';
        entry->ifa.ifa_name = entry->name;

        std::memcpy(&entry->addr, &reqs[i].ifr_addr, sizeof(struct sockaddr_in));
        entry->ifa.ifa_addr = reinterpret_cast<struct sockaddr*>(&entry->addr);

        struct ifreq fl {};
        std::strncpy(fl.ifr_name, entry->name, IFNAMSIZ);
        if (::ioctl(fd, SIOCGIFFLAGS, &fl) == 0) {
            entry->ifa.ifa_flags = static_cast<unsigned int>(fl.ifr_flags);
        }

        struct ifreq nm {};
        std::strncpy(nm.ifr_name, entry->name, IFNAMSIZ);
        if (::ioctl(fd, SIOCGIFNETMASK, &nm) == 0) {
            std::memcpy(&entry->mask, &nm.ifr_addr, sizeof(struct sockaddr_in));
            entry->ifa.ifa_netmask = reinterpret_cast<struct sockaddr*>(&entry->mask);
        }

        if (entry->ifa.ifa_flags & IFF_BROADCAST) {
            struct ifreq br {};
            std::strncpy(br.ifr_name, entry->name, IFNAMSIZ);
            if (::ioctl(fd, SIOCGIFBRDADDR, &br) == 0) {
                std::memcpy(&entry->broad, &br.ifr_broadaddr, sizeof(struct sockaddr_in));
                entry->ifa.ifa_ifu.ifu_broadaddr = reinterpret_cast<struct sockaddr*>(&entry->broad);
            }
        }

        if (!head) {
            head = &entry->ifa;
            tail = &entry->ifa;
        } else {
            tail->ifa_next = &entry->ifa;
            tail = &entry->ifa;
        }
    }

    ::close(fd);
    *ifap = head;
    return 0;
}
#endif
