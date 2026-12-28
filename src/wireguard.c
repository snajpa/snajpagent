/* SPDX-License-Identifier: GPL-2.0-only */
/* Network adapter for wireguard-lwip. One worker owns one temporary interface.
 * It runs only in an explicitly launched, configured profile invocation. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "tools_remote.h"
#include "fs.h"
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>
#include <netdb.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/kern_control.h>
#include <sys/sys_domain.h>
#include <sys/sockio.h>
#include <net/if_utun.h>
#include <net/if_dl.h>
#else
#include <linux/if_tun.h>
#endif
#include <wireguard.h>
#include <wireguardif.h>
#include <crypto.h>

struct network {
    uint32_t ip, mask;
};

struct member {
    char key[45];
    unsigned char psk[32];
    bool shared, keepalive;
    struct network routes[WIREGUARD_MAX_SRC_IPS];
    size_t count;
    struct wireguardif_peer peer;
    uint32_t established;
    time_t handshake;
};

struct profile {
    char key[45];
    struct network address;
    uint16_t port;
    struct member members[WIREGUARD_MAX_PEERS];
    size_t count;
};

uint32_t
wireguard_sys_now(void)
{
    return (uint32_t)snag_monotonic_ms();
}

void
wireguard_random_bytes(void *buf, size_t length)
{
    if (snag_random_bytes(buf, length) < 0) _exit(1);
}

static void
timestamp(uint8_t *out, unsigned int subtract)
{
    struct timeval t;
    if (gettimeofday(&t, NULL)) _exit(1);
    uint64_t sec = (uint64_t)t.tv_sec + UINT64_C(0x400000000000000a) - subtract;
    uint32_t ns = (uint32_t)t.tv_usec * 1000u;
    U64TO8_BIG(out, sec);
    U32TO8_BIG(out + 8, ns);
}

void
wireguard_tai64n_now(uint8_t *out)
{
    timestamp(out, 0);
}

bool
wireguard_is_under_load(void)
{
    /* Ask for the library's cookie challenge on handshake bursts. */
    static uint32_t window;
    static unsigned int count;
    uint32_t now = wireguard_sys_now();
    if (now - window >= 1000u) {
        window = now;
        count = 0;
    }
    return ++count > 50;
}

static int
nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

struct udp_pcb *
snag_wg_socket(void)
{
    struct udp_pcb *udp = calloc(1u, sizeof(*udp));
    if (!udp) return NULL;
    udp->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (udp->fd < 0 || nonblock(udp->fd) < 0) {
        snag_wg_close(udp);
        return NULL;
    }
    return udp;
}

void
snag_wg_close(struct udp_pcb *udp)
{
    if (udp->fd >= 0) close(udp->fd);
    free(udp);
}

static struct sockaddr_in
address(uint32_t ip, uint16_t port)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
#ifdef __APPLE__
    addr.sin_len = sizeof(addr);
#endif
    addr.sin_addr.s_addr = ip;
    return addr;
}

int
snag_wg_bind(struct udp_pcb *udp, const ip_addr_t *ip, u16_t port)
{
    struct sockaddr_in addr = address(ip ? *ip : INADDR_ANY, port);
    return bind(udp->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ? ERR_CONN : ERR_OK;
}

int
snag_wg_send(struct udp_pcb *udp, struct pbuf *p, const ip_addr_t *ip, u16_t port)
{
    if (!*ip || !port) return ERR_RTE;
    struct sockaddr_in addr = address(*ip, port);
    return sendto(udp->fd, p->payload, p->len, 0, (struct sockaddr *)&addr,
        sizeof(addr)) == (ssize_t)p->len ? ERR_OK : ERR_CONN;
}

void
snag_wg_input(struct pbuf *b, struct netif *link)
{
    /* Strip authenticated transport padding before passing IPv4 to TUN. */
    struct ip_hdr *ip = b->payload;
    size_t len = ntohs(ip->length);
    if (len >= sizeof(*ip) && len <= b->len && (ip->version & 15u) >= 5u &&
        (size_t)(ip->version & 15u) * 4u <= len) {
#ifdef __APPLE__
        uint32_t family = htonl(AF_INET);
        struct iovec vec[] = {{&family, sizeof(family)}, {b->payload, len}};
        (void)writev(link->tun, vec, 2);
#else
        ssize_t sent = write(link->tun, b->payload, len);
        (void)sent;
#endif
    }
    pbuf_free(b);
}

static char *
trim(char *s)
{
    s += strspn(s, " \r\t\n");
    size_t n = strlen(s);
    while (n && strchr(" \r\t\n", s[n - 1])) s[--n] = 0;
    return s;
}

static bool
number(const char *s, uint16_t *value)
{
    if (!*s || s[strspn(s, "0123456789")]) return false;
    unsigned long n = strtoul(s, NULL, 10);
    if (n > UINT16_MAX) return false;
    *value = (uint16_t)n;
    return true;
}

static bool
network(char *s, struct network *out)
{
    char *prefix = strchr(s, '/');
    if (!prefix) return false;
    *prefix++ = 0;
    uint16_t bits;
    if (!number(prefix, &bits) || bits < 1u || bits > 32u ||
        inet_pton(AF_INET, s, &out->ip) != 1) return false;
    out->mask = htonl(UINT32_MAX << (32u - bits));
    return true;
}

static bool
endpoint(char *s, struct wireguardif_peer *peer)
{
    char *port = strchr(s, ':');
    if (!port || peer->endpoint_ip) return false;
    *port++ = 0;
    if (!*s || !number(port, &peer->endport_port) || !peer->endport_port) return false;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    struct addrinfo *res = NULL;
    if (getaddrinfo(s, NULL, &hints, &res) != 0) return false;
    peer->endpoint_ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return peer->endpoint_ip != 0;
}

static bool
key(const char *s, char *text, unsigned char *secret)
{
    if (strlen(s) != 44u || s[43] != '=' ||
        strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != 43u)
        return false;
    uint8_t bytes[32] = {0};
    size_t n = sizeof(bytes);
    bool ok = wireguard_base64_decode(s, bytes, &n) && n == 32u &&
        memcmp(bytes, (unsigned char[32]){0}, n);
    if (ok && text) memcpy(text, s, 45u);
    if (ok && secret) memcpy(secret, bytes, n);
    crypto_zero(bytes, sizeof(bytes));
    return ok;
}

static bool
property(struct profile *p, struct member *m, char *name, char *value)
{
    if (!*value) return false;
    if (!m) {
        if (!strcmp(name, "Address"))
            return !p->address.mask && network(value, &p->address) && p->address.ip;
        if (!strcmp(name, "PrivateKey")) return !*p->key && key(value, p->key, NULL);
        if (!strcmp(name, "ListenPort")) return !p->port && number(value, &p->port) && p->port;
    } else if (!strcmp(name, "PublicKey")) {
        return !*m->key && key(value, m->key, NULL);
    } else if (!strcmp(name, "PresharedKey")) {
        if (m->shared || !key(value, NULL, m->psk)) return false;
        m->shared = true;
        m->peer.preshared_key = m->psk;
        return true;
    } else if (!strcmp(name, "Endpoint")) {
        return endpoint(value, &m->peer);
    } else if (!strcmp(name, "PersistentKeepalive")) {
        if (m->keepalive || !number(value, &m->peer.keep_alive) ||
            m->peer.keep_alive == WIREGUARDIF_KEEPALIVE_DEFAULT) return false;
        m->keepalive = true;
        return true;
    } else if (!strcmp(name, "AllowedIPs")) {
        while (value) {
            char *next = strchr(value, ',');
            if (next) *next++ = 0;
            if (m->count == WIREGUARD_MAX_SRC_IPS) return false;
            struct network *r = &m->routes[m->count];
            if (!network(trim(value), r) || (r->ip & ~r->mask)) return false;
            /* Upstream selects the first match. Insist on disjoint prefixes
             * so send and receive agree on exactly one peer for every IP. */
            for (size_t i = 0; i < p->count; ++i) {
                struct member *other = &p->members[i];
                for (size_t j = 0; j < other->count; ++j) {
                    const struct network *b = &other->routes[j];
                    if (!((r->ip ^ b->ip) & r->mask & b->mask)) return false;
                }
            }
            ++m->count;
            value = next;
        }
        return true;
    }
    /* In particular, never accept or execute profile hooks. */
    return false;
}

static bool
load(struct profile *p, const char *path, bool server)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    struct stat st;
    if (fd < 0) return false;
    FILE *f = NULL;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077) || !(f = fdopen(fd, "r"))) {
        close(fd);
        return false;
    }
    struct member *m = NULL;
    bool interface = false, ok = false;
    char *buf = NULL;
    size_t size = 0;
    ssize_t len;
    while ((len = getline(&buf, &size, f)) >= 0) {
        if (memchr(buf, 0, (size_t)len)) goto out;
        buf[strcspn(buf, "#")] = 0;
        char *s = trim(buf);
        if (!*s) continue;
        if (!interface) {
            if (strcmp(s, "[Interface]")) goto out;
            interface = true;
        } else if (!strcmp(s, "[Peer]")) {
            if (p->count == WIREGUARD_MAX_PEERS) goto out;
            m = &p->members[p->count++];
            wireguardif_peer_init(&m->peer);
            m->peer.keep_alive = 0;
            m->peer.public_key = m->key;
        } else {
            char *value = strchr(s, '=');
            if (!value) goto out;
            *value++ = 0;
            if (!property(p, m, trim(s), trim(value))) goto out;
        }
    }
    if (!feof(f) || ferror(f) || !p->address.ip || !*p->key || !p->count ||
        (server && !p->port)) goto out;
    for (size_t i = 0; i < p->count; ++i) {
        m = &p->members[i];
        if (!*m->key || !m->count || (!server && !m->peer.endpoint_ip)) goto out;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(m->key, p->members[j].key)) goto out;
        for (size_t j = 0; j < m->count; ++j) {
            const struct network *r = &m->routes[j];
            for (size_t k = 0; k < p->count; ++k) {
                uint32_t ip = p->members[k].peer.endpoint_ip;
                if (ip && !((ip ^ r->ip) & r->mask)) goto out;
            }
        }
    }
    ok = true;
out:
    if (buf) crypto_zero(buf, size);
    free(buf);
    fclose(f);
    return ok;
}

/* Request a new, nonpersistent device. Never take over, rename or delete
 * an existing host interface. Closing this descriptor releases its routes. */
static int
new_tun(char name[IFNAMSIZ])
{
#ifdef __APPLE__
    int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
    if (fd < 0) return -1;
    struct ctl_info ctl = {.ctl_name = UTUN_CONTROL_NAME};
    struct sockaddr_ctl addr = {.sc_len = sizeof(addr), .sc_family = AF_SYSTEM,
        .ss_sysaddr = AF_SYS_CONTROL};
    if (ioctl(fd, CTLIOCGINFO, &ctl) < 0) goto fail;
    addr.sc_id = ctl.ctl_id;
    socklen_t len = IFNAMSIZ;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_IFNAME, name, &len) < 0 ||
        !memchr(name, '\0', IFNAMSIZ)) goto fail;
#else
    int fd = open("/dev/net/tun", O_RDWR);
    if (fd < 0) return -1;
    struct ifreq req = {0};
    req.ifr_flags = (short)(IFF_TUN | IFF_NO_PI | IFF_TUN_EXCL);
    memcpy(req.ifr_name, name, IFNAMSIZ);
    if (ioctl(fd, (int)TUNSETIFF, &req) < 0) goto fail;
#endif
    if (!nonblock(fd)) return fd;
fail:
    close(fd);
    return -1;
}

static int
add_route(int fd, char *name, const struct network *r)
{
    struct sockaddr_in dst = address(r->ip, 0), mask = address(r->mask, 0);
#ifdef __APPLE__
    (void)fd;
    int control = socket(PF_ROUTE, SOCK_RAW, AF_INET);
    if (control < 0) return -1;
    unsigned int index = if_nametoindex(name);
    struct {
        struct rt_msghdr hdr;
        struct sockaddr_in dest;
        struct sockaddr_dl gateway;
        struct sockaddr_in mask;
    } msg = {0};
    msg.hdr.rtm_msglen = sizeof(msg);
    msg.hdr.rtm_version = RTM_VERSION;
    msg.hdr.rtm_type = RTM_ADD;
    msg.hdr.rtm_index = (unsigned short)index;
    msg.hdr.rtm_flags = RTF_UP | RTF_STATIC | (r->mask == UINT32_MAX ? RTF_HOST : 0);
    msg.hdr.rtm_addrs = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
    msg.hdr.rtm_seq = 1;
    msg.dest = dst;
    msg.gateway.sdl_len = sizeof(msg.gateway);
    msg.gateway.sdl_family = AF_LINK;
    msg.gateway.sdl_index = (unsigned short)index;
    msg.mask = mask;
    int rc = index && write(control, &msg, sizeof(msg)) == (ssize_t)sizeof(msg) ? 0 : -1;
    close(control);
    return rc;
#else
    struct rtentry rt = {0};
    memcpy(&rt.rt_dst, &dst, sizeof(dst));
    memcpy(&rt.rt_genmask, &mask, sizeof(mask));
    rt.rt_flags = RTF_UP | (r->mask == UINT32_MAX ? RTF_HOST : 0);
    rt.rt_dev = name;
    return ioctl(fd, SIOCADDRT, &rt);
#endif
}

static int
configure(int fd, char *name, const struct profile *p)
{
    struct ifreq req = {0};
    memcpy(req.ifr_name, name, IFNAMSIZ);
    req.ifr_mtu = WIREGUARDIF_MTU;
    if (ioctl(fd, SIOCSIFMTU, &req) < 0) return -1;
    /* Scope routing to AllowedIPs, even when the profile's interface address
     * has a wider prefix. Do not silently route unrelated destinations. */
    struct sockaddr_in ip = address(p->address.ip, 0), mask = address(UINT32_MAX, 0);
#ifdef __APPLE__
    struct ifaliasreq alias = {0};
    memcpy(alias.ifra_name, name, IFNAMSIZ);
    memcpy(&alias.ifra_addr, &ip, sizeof(ip));
    memcpy(&alias.ifra_broadaddr, &ip, sizeof(ip));
    memcpy(&alias.ifra_mask, &mask, sizeof(mask));
    if (ioctl(fd, SIOCAIFADDR, &alias) < 0) return -1;
#else
    memcpy(&req.ifr_addr, &ip, sizeof(ip));
    if (ioctl(fd, SIOCSIFADDR, &req) < 0) return -1;
    memcpy(&req.ifr_netmask, &mask, sizeof(mask));
    if (ioctl(fd, SIOCSIFNETMASK, &req) < 0) return -1;
#endif
    if (ioctl(fd, SIOCGIFFLAGS, &req) < 0) return -1;
    req.ifr_flags |= IFF_UP;
    if (ioctl(fd, SIOCSIFFLAGS, &req) < 0) return -1;
    for (size_t i = 0; i < p->count; ++i) {
        const struct member *m = &p->members[i];
        for (size_t j = 0; j < m->count; ++j)
            if (add_route(fd, name, &m->routes[j]) < 0) return -1;
    }
    return 0;
}

static int
start_device(struct netif *link, struct profile *p)
{
    struct wireguardif_init_data settings = {.private_key = p->key, .listen_port = p->port};
    link->state = &settings;
    if (wireguardif_init(link) != ERR_OK) return -1;
    struct wireguard_device *d = link->state;
    for (size_t i = 0; i < p->count; ++i) {
        struct member *m = &p->members[i];
        m->peer.allowed_ip = m->routes[0].ip;
        m->peer.allowed_mask = m->routes[0].mask;
        /* Peers use wall time. Apply the upstream startup timestamp policy
         * with a short tolerance for clocks on separate machines. */
        timestamp(m->peer.greatest_timestamp, 180);
        uint16_t index;
        if (wireguardif_add_peer(link, &m->peer, &index) != ERR_OK || index != i) return -1;
        for (size_t j = 1; j < m->count; ++j) {
            struct wireguard_allowed_ip *a = &d->peers[i].allowed_source_ips[j];
            a->ip = m->routes[j].ip;
            a->mask = m->routes[j].mask;
            a->valid = true;
        }
        if (m->peer.endpoint_ip && wireguardif_connect(link, index) != ERR_OK) return -1;
        crypto_zero(m->psk, sizeof(m->psk));
    }
    crypto_zero(p->key, sizeof(p->key));
    return 0;
}

static void
receive_packet(struct wireguard_device *d)
{
    struct sockaddr_in remote;
    socklen_t len = sizeof(remote);
    struct pbuf *b = pbuf_alloc(PBUF_RAM, UINT16_MAX, PBUF_RAM);
    if (!b) return;
    ssize_t n = recvfrom(d->udp_pcb->fd, b->payload, b->len, 0,
        (struct sockaddr *)&remote, &len);
    if (n <= 0 || len != sizeof(remote) || remote.sin_family != AF_INET) {
        free(b);
        return;
    }
    b->len = b->tot_len = (size_t)n;
    d->udp_pcb->input(d, d->udp_pcb, b, &remote.sin_addr.s_addr, ntohs(remote.sin_port));
}

static bool
send_packet(struct netif *link)
{
    struct {
        struct ip_hdr ip;
        unsigned char rest[WIREGUARDIF_MTU - sizeof(struct ip_hdr)];
    } packet;
#ifdef __APPLE__
    uint32_t family;
    struct iovec vec[] = {{&family, sizeof(family)}, {&packet, sizeof(packet)}};
    ssize_t n = readv(link->tun, vec, 2);
    if (n > 0) {
        if (n <= (ssize_t)sizeof(family) || family != htonl(AF_INET)) return true;
        n -= (ssize_t)sizeof(family);
    }
#else
    ssize_t n = read(link->tun, &packet, sizeof(packet));
#endif
    if (n <= 0) return n < 0 && (errno == EAGAIN || errno == EINTR);
    if (n >= (ssize_t)sizeof(packet.ip) && IPH_V(&packet.ip) == 4 &&
        ntohs(packet.ip.length) == n) {
        struct pbuf b = {(size_t)n, (size_t)n, &packet};
        link->output(link, &b, &packet.ip.dst);
    }
    return true;
}

static int
control_socket(const char *path, bool listen_here)
{
    struct sockaddr_un un = {.sun_family = AF_UNIX};
    if (!snag_strcpy(un.sun_path, sizeof(un.sun_path), path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (listen_here ? bind(fd, (struct sockaddr *)&un, sizeof(un)) < 0 ||
        listen(fd, SOMAXCONN) < 0 : connect(fd, (struct sockaddr *)&un, sizeof(un)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool
request(int fd, const struct profile *p, bool server)
{
    /* Only the owner can reach the control socket. Never expose a raw
     * configuration or a key-setting operation through this interface. */
    struct timeval limit = {2, 0};
    unsigned char op;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) < 0 ||
        read(fd, &op, 1) != 1 || (op >= 'a') != server) return false;
    if (op == 'D' || op == 'd') return true;
    if (op == 'S' || op == 's') {
        for (size_t i = 0; i < p->count; ++i) {
            const struct member *m = &p->members[i];
            char line[80];
            int n = snprintf(line, sizeof(line), "%s\t%lld\n", m->key, (long long)m->handshake);
            if (n <= 0 || n >= (int)sizeof(line) || snag_write_full(fd, line, (size_t)n) < 0)
                return false;
        }
    } else if (op != 'U' && op != 'u') return false;
    (void)snag_write_full(fd, "\0", 1u);
    return false;
}

static void
loop(int ctl, struct netif *link, struct profile *p, bool server)
{
    struct wireguard_device *d = link->state;
    struct pollfd fds[] = {{ctl, POLLIN, 0}, {d->udp_pcb->fd, POLLIN, 0},
        {link->tun, POLLIN, 0}};
    uint64_t next = 0;
    for (;;) {
        uint64_t now = snag_monotonic_ms();
        if (now >= next) {
            link->timer(d);
            next = now + link->interval;
        }
        if (poll(fds, 3u, (int)(next - now)) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((fds[0].revents | fds[1].revents | fds[2].revents) & (POLLHUP | POLLNVAL)) break;
        if (fds[0].revents & POLLIN) {
            int fd = accept(ctl, NULL, NULL);
            if (fd >= 0) {
                if (request(fd, p, server)) {
                    close(link->tun);
                    close(d->udp_pcb->fd);
                    (void)snag_write_full(fd, "\0", 1u);
                    close(fd);
                    return;
                }
                close(fd);
            }
        }
        if (fds[1].revents & POLLIN) {
            receive_packet(d);
            for (size_t i = 0; i < p->count; ++i) {
                struct member *m = &p->members[i];
                const struct wireguard_keypair *k = &d->peers[i].curr_keypair;
                if (k->valid && k->keypair_millis != m->established) {
                    m->established = k->keypair_millis;
                    m->handshake = time(NULL);
                }
            }
        }
        if ((fds[2].revents & (POLLERR | POLLIN)) && !send_packet(link)) break;
    }
}

static int
worker(const char *name, const char *path, bool server, int ready)
{
    if (setsid() < 0) return 1;
    int null = open("/dev/null", O_RDWR);
    if (null < 0) return 1;
    for (int i = 0; i < 3; ++i)
        if (dup2(null, i) < 0) return 1;
    if (null > 2) close(null);
    char file[32];
    snprintf(file, sizeof(file), "%s.lock", name);
    int lock = open(file, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK, 0600);
    struct stat st;
    if (lock < 0 || fstat(lock, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077) || snag_lock_file(lock, false)) return 1;
    snprintf(file, sizeof(file), "%s.conf", name);
    struct profile *p = calloc(1u, sizeof(*p));
    if (!p || !load(p, file, server)) return 1;
    struct netif link = {.tun = -1};
    if (start_device(&link, p) < 0) return 1;
    struct wireguard_device *d = link.state;
    char interface[IFNAMSIZ] = {0};
    if (!snag_strcpy(interface, sizeof(interface), name)) return 1;
    link.tun = new_tun(interface);
    if (link.tun < 0 || configure(d->udp_pcb->fd, interface, p)) return 1;
    if (!lstat(path, &st)) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid() || unlink(path)) return 1;
    } else if (errno != ENOENT) return 1;
    int ctl = control_socket(path, true);
    if (ctl < 0) return 1;
    if (!snag_write_full(ready, "1", 1u)) {
        close(ready);
        loop(ctl, &link, p, server);
    }
    close(ctl);
    unlink(path);
    return 0;
}

int
snag_wireguard_main(int argc, char **argv)
{
    const char *names = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (argc != 4 || argv[0][0] != '/' || !*argv[1] || strchr("_.-", argv[1][0]) ||
        strlen(argv[1]) > 15u || argv[1][strspn(argv[1], names)] ||
        !snag_string_in(argv[2], "client server") ||
        !snag_string_in(argv[3], "up status down check")) return 2;
    bool server = !strcmp(argv[2], "server");
    const char *name = argv[1];
    umask(077);
    struct stat st;
    if (chdir(argv[0]) || lstat("wireguard", &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 077) || chdir("wireguard")) return 1;
    char path[32];
    if (!strcmp(argv[3], "check")) {
        snprintf(path, sizeof(path), "%s.conf", name);
        struct profile *p = calloc(1u, sizeof(*p));
        if (!p) return 1;
        bool ok = load(p, path, server);
        crypto_zero(p, sizeof(*p));
        free(p);
        return ok ? 0 : 1;
    }
    snprintf(path, sizeof(path), "%s.sock", name);
    int fd = control_socket(path, false);
    if (fd >= 0) {
        unsigned char op = (unsigned char)argv[3][0];
        if (!server) op -= 'a' - 'A';
        if (snag_write_full(fd, &op, 1u) < 0) return 1;
        unsigned char data[4096];
        for (;;) {
            ssize_t n = read(fd, data, sizeof(data));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return 1;
            bool done = !data[n - 1];
            if (done) --n;
            if (n && (argv[3][0] != 's' || snag_write_full(STDOUT_FILENO, data,
                    (size_t)n) < 0)) return 1;
            if (done) return 0;
        }
    }
    if (strcmp(argv[3], "up") || (errno != ENOENT && errno != ECONNREFUSED)) return 1;
    int pipes[2];
    if (pipe(pipes)) return 1;
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (!pid) {
        close(pipes[0]);
        _exit(worker(name, path, server, pipes[1]));
    }
    close(pipes[1]);
    unsigned char ok;
    ssize_t n;
    do n = read(pipes[0], &ok, 1); while (n < 0 && errno == EINTR);
    close(pipes[0]);
    if (n == 1 && ok == '1') return 0;
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return 1;
}
