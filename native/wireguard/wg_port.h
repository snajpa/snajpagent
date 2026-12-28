/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAG_WG_PORT_H
#define SNAG_WG_PORT_H

/* Only the wireguard-lwip network interface uses these definitions. Its
 * pbufs are contiguous and its single timer runs in the worker's poll loop. */
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_CHECKSUM_CTRL_PER_NETIF 0
#define LWIP_UNUSED_ARG(x) ((void)(x))
#define LWIP_ASSERT(text, cond) assert(cond)
#define PP_NTOHS(x) ntohs(x)
#define PP_NTOHL(x) ntohl(x)
#define mem_calloc calloc
#define mem_free free

typedef int err_t;
typedef uint16_t u16_t;
typedef uint32_t ip_addr_t, ip4_addr_t;
enum { ERR_OK, ERR_MEM, ERR_RTE, ERR_CONN, ERR_ARG, PBUF_RAM, PBUF_TRANSPORT };
struct ip_hdr {
    uint8_t version, tos;
    uint16_t length, id, offset;
    uint8_t ttl, protocol;
    uint16_t checksum;
    uint32_t src, dst;
};
#define IP_HLEN sizeof(struct ip_hdr)
#define IPH_V(h) ((h)->version >> 4)
#define IPH_LEN(h) ((h)->length)
#define IP_ADDR_ANY NULL
#define IP_IS_V4(a) ((a) != NULL)
#define ip_2_ip4(a) (a)
#define ip4_addr_get_u32(a) (*(a))
#define ip4_addr_set_any(a) (*(a) = 0)
#define ip_addr_isany(a) (!*(a))
#define ip_addr_cmp(a, b) (*(a) == *(b))
#define ip_addr_copy_from_ip4(a, b) ((a) = (b))
#define ip_addr_netcmp(a, b, m) (((*(a) ^ *(b)) & *(m)) == 0)

struct pbuf {
    size_t len, tot_len;
    void *payload;
};
struct netif {
    void *state, *linkoutput;
    char name[2];
    unsigned int flags, hwaddr_len, mtu;
    err_t (*output)(struct netif *, struct pbuf *, const ip4_addr_t *);
    void (*timer)(void *);
    unsigned int interval;
    int tun;
};
struct udp_pcb {
    int fd;
    void (*input)(void *, struct udp_pcb *, struct pbuf *, const ip_addr_t *, u16_t);
};
#define netif_set_link_down(n) ((n)->flags = 0)
#define netif_set_link_up(n) ((n)->flags = 1)
#define udp_bind_netif(u, n) ((void)0)
#define udp_recv(u, fn, d) ((u)->input = (fn))
#define sys_timeout(ms, fn, d) ((d)->netif->timer = (fn), (d)->netif->interval = (ms))
#define pbuf_free free
#define pbuf_copy_partial(b, dst, n, off) memcpy(dst, (uint8_t *)(b)->payload + (off), n)
#define pbuf_take(b, src, n) (memcpy((b)->payload, src, n), ERR_OK)
static inline struct pbuf *pbuf_alloc(int layer, size_t n, int type)
{
    (void)layer;
    (void)type;
    if (n > UINT16_MAX) return NULL;
    struct pbuf *b = malloc(sizeof(*b) + n);
    if (b) *b = (struct pbuf){n, n, b + 1};
    return b;
}
struct udp_pcb *snag_wg_socket(void);
void snag_wg_close(struct udp_pcb *);
int snag_wg_bind(struct udp_pcb *, const ip_addr_t *, u16_t);
int snag_wg_send(struct udp_pcb *, struct pbuf *, const ip_addr_t *, u16_t);
void snag_wg_input(struct pbuf *, struct netif *);
#define udp_new snag_wg_socket
#define udp_remove snag_wg_close
#define udp_bind snag_wg_bind
#define udp_sendto snag_wg_send
#define ip_input snag_wg_input
#endif
