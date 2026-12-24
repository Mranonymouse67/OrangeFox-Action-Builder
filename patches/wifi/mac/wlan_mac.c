/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: Apache-2.0
 *
 * WLAN MAC provisioning for sky (qca_cld3_adrastea).
 * Writes the existing wlan_mac.bin format.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The driver requests wlan/qca_cld/adrastea/wlan_mac.bin, next to WCNSS_qcom_cfg.ini.
 * Both can be overridden at build time with -DMAC_DIR=... -DMAC_PATH=... */
#ifndef MAC_DIR
#define MAC_DIR  "/vendor/firmware/wlan/qca_cld/adrastea"
#endif
#ifndef MAC_PATH
#define MAC_PATH MAC_DIR "/wlan_mac.bin"
#endif

static uint64_t fnv1a64(const char *serial) {
    uint64_t hash = UINT64_C(1469598103934665603);
    const char *sections[] = { "AERA-WLAN-v1:", serial };
    for (size_t part = 0; part < 2; ++part) {
        const unsigned char *p = (const unsigned char *) sections[part];
        while (*p) {
            hash ^= *p++;
            hash *= UINT64_C(1099511628211);
        }
    }
    return hash;
}

/*
 * --dms: the Wi-Fi driver (icnss2, DT "use-nv-mac") asks the modem's DMS service
 * for a MAC and, with no modem running, waits twice for 12 s. Stand in for DMS
 * and answer "MAC not provisioned": the driver stops waiting and uses
 * wlan_mac.bin, as it did after the timeouts. Does nothing if a real DMS exists.
 */
#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
#define QRTR_CTRL_PORT 0xfffffffeu
enum { QRTR_NEW_SERVER = 4, QRTR_NEW_LOOKUP = 10 };
#define DMS_SERVICE 2u
#define DMS_INSTANCE 1u /* version 1, instance 0 */

struct qrtr_addr { unsigned short family; uint32_t node; uint32_t port; };
struct qrtr_ctrl { uint32_t cmd, service, instance, node, port; }; /* LE, as arm64 */

static int ctrl_send(int fd, uint32_t node, const struct qrtr_ctrl *pkt) {
    const struct qrtr_addr to = { AF_QIPCRTR, node, QRTR_CTRL_PORT };
    return sendto(fd, pkt, sizeof(*pkt), 0, (const struct sockaddr *)&to,
                  sizeof(to)) == (ssize_t)sizeof(*pkt) ? 0 : -1;
}

static int qrtr_open(struct qrtr_addr *self) {
    const int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    socklen_t len = sizeof(*self);
    if (fd >= 0 && getsockname(fd, (struct sockaddr *)self, &len) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Waits up to ms for one datagram. */
static ssize_t receive(int fd, void *buf, size_t size, struct qrtr_addr *from, int ms) {
    struct pollfd p = { fd, POLLIN, 0 };
    socklen_t len = sizeof(*from);
    if (poll(&p, 1, ms) <= 0) return -1;
    return recvfrom(fd, buf, size, 0, (struct sockaddr *)from, &len);
}

static int dms_exists(void) {
    struct qrtr_addr self, from;
    struct qrtr_ctrl pkt = { QRTR_NEW_LOOKUP, DMS_SERVICE, DMS_INSTANCE, 0, 0 };
    int found = 0;
    const int fd = qrtr_open(&self);
    if (fd < 0) return 0;
    if (ctrl_send(fd, self.node, &pkt) == 0) {
        /* existing servers, then an all-zero entry */
        while (receive(fd, &pkt, sizeof(pkt), &from, 500) == (ssize_t)sizeof(pkt)) {
            if (pkt.cmd != QRTR_NEW_SERVER) continue;
            if (!pkt.service && !pkt.node && !pkt.port) break;
            found = 1;
        }
    }
    close(fd); /* also drops the lookup */
    return found;
}

static int serve_dms(void) {
    struct qrtr_addr self, from;
    if (dms_exists()) {
        puts("dms stub: modem DMS is up, not needed");
        return 0;
    }
    const int fd = qrtr_open(&self);
    if (fd < 0) {
        perror("dms stub: qrtr socket");
        return 1;
    }
    const struct qrtr_ctrl announce =
        { QRTR_NEW_SERVER, DMS_SERVICE, DMS_INSTANCE, self.node, self.port };
    if (ctrl_send(fd, self.node, &announce) != 0) {
        perror("dms stub: announce");
        close(fd);
        return 1;
    }
    const time_t end = time(NULL) + 90;
    while (time(NULL) < end) {
        unsigned char req[64];
        const ssize_t n = receive(fd, req, sizeof(req), &from, 1000);
        /* QMI header: type, txn, msg id, length. 0x005C = get MAC address */
        if (n < 7 || from.port == QRTR_CTRL_PORT ||
            req[0] != 0 || req[3] != 0x5c || req[4] != 0)
            continue;
        const unsigned char resp[] = {
            2, req[1], req[2], 0x5c, 0, 7, 0,
            0x02, 4, 0, 1, 0, 16, 0, /* result: failure, MAC not provisioned */
        };
        if (sendto(fd, resp, sizeof(resp), 0, (const struct sockaddr *)&from,
                   sizeof(from)) != (ssize_t)sizeof(resp)) {
            perror("dms stub: reply");
            break;
        }
        puts("dms stub: told the Wi-Fi driver there is no modem MAC");
        sleep(1);
        break;
    }
    close(fd); /* withdraws the service */
    return 0;
}

/* Usage: wlan_mac <serial> | --dms. Static build, so fox_wifi.sh reads the property. */
int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--dms") == 0) return serve_dms();
    const char *serial = argc > 1 ? argv[1] : "";
    if (!serial[0]) {
        fputs("early MAC: no serial property; refusing shared fallback MAC\n", stderr);
        return 1;
    }

    /* /vendor must be the recovery ramdisk, not a mounted live-ROM partition. */
    FILE *mounts = fopen("/proc/mounts", "r");
    if (!mounts) {
        perror("early MAC: open /proc/mounts");
        return 1;
    }
    char line[1024];
    while (fgets(line, sizeof(line), mounts)) {
        char device[256], mountpoint[256];
        if (sscanf(line, "%255s %255s", device, mountpoint) == 2 &&
            strcmp(mountpoint, "/vendor") == 0) {
            fclose(mounts);
            fputs("early MAC: /vendor is mounted; refusing to write to ROM\n", stderr);
            return 1;
        }
    }
    fclose(mounts);

    struct stat st;
    if (stat(MAC_DIR, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fputs("early MAC: recovery firmware directory missing\n", stderr);
        return 1;
    }

    const uint64_t hash = fnv1a64(serial);
    /* 0x02 = locally administered, unicast */
    const unsigned char mac[6] = {
        0x02,
        (unsigned char)(hash),
        (unsigned char)(hash >> 8),
        (unsigned char)(hash >> 16),
        (unsigned char)(hash >> 24),
        (unsigned char)(hash >> 32),
    };
    char contents[64];
    const int length = snprintf(contents, sizeof(contents),
        "Intf0MacAddress=%02X%02X%02X%02X%02X%02X\n",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    if (length <= 0 || (size_t)length >= sizeof(contents)) return 1;

    const int fd = open(MAC_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) {
        perror("early MAC: create wlan_mac.bin");
        return 1;
    }
    ssize_t written = 0;
    while (written < length) {
        const ssize_t count = write(fd, contents + written, (size_t)(length - written));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            perror("early MAC: write wlan_mac.bin");
            close(fd);
            return 1;
        }
        written += count;
    }
    if (fchmod(fd, 0644) != 0) {
        perror("early MAC: chmod wlan_mac.bin");
        close(fd);
        return 1;
    }
    if (close(fd) != 0) {
        perror("early MAC: close wlan_mac.bin");
        return 1;
    }
    puts("early MAC: generated AERA-compatible per-device wlan_mac.bin");
    return 0;
}
