#ifndef UTIL_H
#define UTIL_H

#ifdef __cplusplus
extern "C" {
#endif

#include "rtp.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

uint32_t compute_checksum(const void *pkt, size_t n_bytes);

#define RTP_SEQ_MASK ((1U << 30) - 1U)

// 递增seq，超过范围后回绕。
uint32_t rtp_seq_next(uint32_t seq_num);

// 计算30-bit序号空间中从from向右到to的模距离。
uint32_t rtp_seq_distance(uint32_t from, uint32_t to);

// IPv4地址和UDP端口都相同时返回1，否则返回0。
int rtp_same_peer(const struct sockaddr_in *lhs,
                  const struct sockaddr_in *rhs);

typedef struct RtpTimer {
    struct timespec deadline;
} rtp_timer_t;

// 从当前单调时钟开始计时，timeout_ms后到期。成功返回0。
int rtp_timer_start(rtp_timer_t *timer, uint32_t timeout_ms);

// 已到期返回1，未到期返回0，获取时钟失败返回-1。
int rtp_timer_expired(const rtp_timer_t *timer);

// 返回剩余毫秒数（向上取整），已到期返回0，失败返回-1。
int rtp_timer_remaining_ms(const rtp_timer_t *timer);

// 检查checksum；expected_flags非0时同时检查flags，传0则跳过flags检查。
int rtp_checkpkt(const rtp_packet_t *pkt, uint8_t expected_flags);

// Use it to initialize a complete RTP packet.
rtp_packet_t rtp_makepkt(uint32_t seq_num, uint8_t flags,
                         const void *payload, size_t length);

/*
 * 发送一个完整的 RTP 报文，一次调用只发送一个 UDP datagram。
 *
 * 发送前检查：
 *   1. pkt 不能为 NULL；
 *   2. pkt->rtp.length 不能超过 PAYLOAD_MAX。
 *
 * 实际发送的长度为 sizeof(rtp_header_t) + pkt->rtp.length，
 * 不会发送 rtp_packet_t 中未使用的 payload 空间。函数会复制报文，
 * 将副本的 checksum 置 0 后重新计算，因此不会修改调用者的 pkt。
 * 该函数不检查 flags、seq_num 或当前协议阶段是否匹配。
 * sendto 被 EINTR 中断时会重试。
 *
 * 成功返回发送字节数；失败返回 -1。pkt 为 NULL 时 errno=EINVAL，
 * payload 过长时 errno=EMSGSIZE，异常短发送时 errno=EIO，
 * 其他错误保留 sendto 设置的 errno。
 */
ssize_t rtp_sendto(int sockfd, const rtp_packet_t *pkt,
                   const struct sockaddr *dest_addr, socklen_t addrlen);

/*
 * 接收一个完整的 RTP 报文，一次调用只读取一个 UDP datagram。
 * src_addr/addrlen 由 recvfrom 填入该 datagram 的发送端地址。
 *
 * 收到后检查：
 *   1. pkt 不能为 NULL；
 *   2. datagram 至少包含完整 RTP header，且不能大于 rtp_packet_t；
 *   3. header.length 不超过 PAYLOAD_MAX；
 *   4. datagram 实际长度必须等于 sizeof(rtp_header_t) + header.length；
 *   5. seq_num 必须在 30-bit 合法范围内。
 *
 * 该函数不检查 checksum、flags 和 seq_num 是否等于某个期望值。
 * 调用者收到报文后，
 * 应根据 SYN、ACK、FIN 或数据传输阶段调用 rtp_checkpkt。
 * recvfrom 被 EINTR 中断时会重试；MSG_TRUNC 用于发现超长 datagram。
 *
 * 成功时才会将报文复制到 pkt，并返回接收字节数。pkt 为 NULL
 * 时返回 -1 且 errno=EINVAL；格式或长度错误时 errno=EBADMSG；
 * 超时通常为 EAGAIN/EWOULDBLOCK；
 * 其他错误保留 recvfrom 设置的 errno。
 */
ssize_t rtp_recvfrom(int sockfd, rtp_packet_t *pkt,
                     struct sockaddr *src_addr, socklen_t *addrlen);

/*
 * 在timer的固定deadline前等待并接收一个RTP datagram。
 * 收到报文返回字节数；deadline到期返回0；错误返回-1并设置errno。
 * EINTR之后会重新计算剩余时间，不会重置deadline。
 */
ssize_t rtp_recvfrom_timed(int sockfd, rtp_packet_t *pkt,
                           struct sockaddr *src_addr, socklen_t *addrlen,
                           const rtp_timer_t *timer);

// Use it to display a help message
#define LOG_MSG(...)                                                    \
    do {                                                                \
        fprintf(stdout, "\033[40;32m[ INFO     ] \033[0m" __VA_ARGS__); \
        fflush(stdout);                                                 \
    } while (0)

// Use it to display debug information. Turn it on/off in CMakeLists.txt
#ifdef LDEBUG
#define LOG_DEBUG(...)                                                  \
    do {                                                                \
        fprintf(stderr, "\033[40;33m[ DEBUG    ] \033[0m" __VA_ARGS__); \
        fflush(stderr);                                                 \
    } while (0)
#else
#define LOG_DEBUG(...)
#endif

// Use it when an unrecoverable error happened
#define LOG_FATAL(...)                                                  \
    do {                                                                \
        fprintf(stderr, "\033[40;31m[ FATAL    ] \033[0m" __VA_ARGS__); \
        fflush(stderr);                                                 \
        exit(1);                                                        \
    } while (0)

#ifdef __cplusplus
}
#endif

#endif
