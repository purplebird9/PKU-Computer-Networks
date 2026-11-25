#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "util.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <string.h>

static uint32_t crc32_for_byte(uint32_t r) {
    for (int j = 0; j < 8; ++j) r = (r & 1 ? 0 : (uint32_t)0xEDB88320L) ^ r >> 1;
    return r ^ (uint32_t)0xFF000000L;
}

static void crc32(const void* data, size_t n_bytes, uint32_t* crc) {
    static uint32_t table[0x100];
    if (!*table)
        for (size_t i = 0; i < 0x100; ++i) table[i] = crc32_for_byte(i);
    for (size_t i = 0; i < n_bytes; ++i)
        *crc = table[(uint8_t)*crc ^ ((uint8_t*)data)[i]] ^ *crc >> 8;
}

// Computes checksum for `n_bytes` of data
//
// Hint 1: Before computing the checksum, you should set everything up
// and set the "checksum" field to 0. And when checking if a packet
// has the correct check sum, don't forget to set the "checksum" field
// back to 0 before invoking this function.
//
// Hint 2: `len + sizeof(rtp_header_t)` is the real length of a rtp
// data packet.
uint32_t compute_checksum(const void* pkt, size_t n_bytes) {
    uint32_t crc = 0;
    crc32(pkt, n_bytes, &crc);
    return crc;
}

uint32_t rtp_seq_next(uint32_t seq_num) {
    return (seq_num + 1U) & RTP_SEQ_MASK;
}

uint32_t rtp_seq_distance(uint32_t from, uint32_t to) {
    return (to - from) & RTP_SEQ_MASK;
}

int rtp_same_peer(const struct sockaddr_in* lhs,
                  const struct sockaddr_in* rhs) {
    return lhs->sin_addr.s_addr == rhs->sin_addr.s_addr &&
           lhs->sin_port == rhs->sin_port;
}

int rtp_timer_start(rtp_timer_t* timer, uint32_t timeout_ms) {
    if (timer == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &timer->deadline) < 0) return -1;

    timer->deadline.tv_sec += (time_t)(timeout_ms / 1000U);
    timer->deadline.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (timer->deadline.tv_nsec >= 1000000000L) {
        timer->deadline.tv_sec++;
        timer->deadline.tv_nsec -= 1000000000L;
    }
    return 0;
}

int rtp_timer_remaining_ms(const rtp_timer_t* timer) {
    if (timer == NULL) {
        errno = EINVAL;
        return -1;
    }

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return -1;

    int64_t seconds = (int64_t)timer->deadline.tv_sec - now.tv_sec;
    int64_t nanoseconds =
        (int64_t)timer->deadline.tv_nsec - now.tv_nsec;
    if (nanoseconds < 0) {
        seconds--;
        nanoseconds += 1000000000LL;
    }
    if (seconds < 0 || (seconds == 0 && nanoseconds == 0)) return 0;

    uint64_t remaining = (uint64_t)seconds * 1000U +
                         ((uint64_t)nanoseconds + 999999U) / 1000000U;
    return remaining > INT_MAX ? INT_MAX : (int)remaining;
}

int rtp_timer_expired(const rtp_timer_t* timer) {
    int remaining = rtp_timer_remaining_ms(timer);
    if (remaining < 0) return -1;
    return remaining == 0;
}


int rtp_checkpkt(const rtp_packet_t* pkt, uint8_t expected_flags) {

    // 检查payload
    const uint8_t valid_flags = RTP_SYN | RTP_ACK | RTP_FIN;
    if (pkt == NULL || pkt->rtp.length > PAYLOAD_MAX) {
        return 0;
    }

    // SYN、ACK、FIN及其组合都不能携带payload
    if ((pkt->rtp.flags & valid_flags) != 0 && pkt->rtp.length != 0) {
        return 0;
    }

    // 检查flag
    if (expected_flags != 0 && // expected_flags传0，就跳过flag检查
        ((expected_flags & (uint8_t)~valid_flags) != 0 ||
         ((expected_flags & RTP_SYN) != 0 &&
          (expected_flags & RTP_FIN) != 0) ||
         pkt->rtp.flags != expected_flags)) {
        return 0;
    }

    // 检查checksum
    size_t pkt_size = sizeof(rtp_header_t) + pkt->rtp.length;
    rtp_packet_t checked_pkt = {0};
    memcpy(&checked_pkt, pkt, pkt_size);
    uint32_t received_checksum = checked_pkt.rtp.checksum;
    checked_pkt.rtp.checksum = 0;
    return compute_checksum(&checked_pkt, pkt_size) == received_checksum;
}



rtp_packet_t rtp_makepkt(uint32_t seq_num, uint8_t flags,
                         const void* payload, size_t length) {
    rtp_packet_t pkt = {0};
    const uint8_t valid_flags = RTP_SYN | RTP_ACK | RTP_FIN;
    if (seq_num >= (1U << 30) ||
        (flags & (uint8_t)~valid_flags) != 0 ||
        ((flags & RTP_SYN) != 0 && (flags & RTP_FIN) != 0) ||
        (flags != 0 && length != 0) ||
        (payload == NULL && length != 0)) {
        errno = EINVAL;
        return pkt;
    }
    if (length > PAYLOAD_MAX) {
        errno = EMSGSIZE;
        return pkt;
    }

    pkt.rtp.seq_num = seq_num;
    pkt.rtp.length = (uint16_t)length;
    pkt.rtp.flags = flags;
    if (length != 0) memcpy(pkt.payload, payload, length);

    size_t pkt_size = sizeof(rtp_header_t) + length;
    pkt.rtp.checksum = compute_checksum(&pkt, pkt_size);
    return pkt;
}

ssize_t rtp_sendto(int sockfd, const rtp_packet_t* pkt,
                   const struct sockaddr* dest_addr, socklen_t addrlen) {
    if (pkt == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (pkt->rtp.length > PAYLOAD_MAX) {
        errno = EMSGSIZE;
        return -1;
    }

    size_t pkt_size = sizeof(rtp_header_t) + pkt->rtp.length;
    rtp_packet_t wire_pkt; // 副本，原始包不能修改。
    memcpy(&wire_pkt, pkt, pkt_size);
    wire_pkt.rtp.checksum = 0;
    wire_pkt.rtp.checksum = compute_checksum(&wire_pkt, pkt_size);

    ssize_t sent;
    do {
        sent = sendto(sockfd, &wire_pkt, pkt_size, 0, dest_addr, addrlen);
    } while (sent < 0 && errno == EINTR);

    if (sent >= 0 && (size_t)sent != pkt_size) {
        errno = EIO;
        return -1;
    }
    return sent;
}

ssize_t rtp_recvfrom(int sockfd, rtp_packet_t* pkt, struct sockaddr* src_addr,
                     socklen_t* addrlen) {
    if (pkt == NULL) {
        errno = EINVAL;
        return -1;
    }

    rtp_packet_t wire_pkt;
    ssize_t received;
    do {
        received = recvfrom(sockfd, &wire_pkt, sizeof(wire_pkt), MSG_TRUNC,
                            src_addr, addrlen);
    } while (received < 0 && errno == EINTR);

    if (received < 0) return -1;
    if ((size_t)received < sizeof(rtp_header_t) || // 报文过短
        (size_t)received > sizeof(wire_pkt) || // 报文过长
        wire_pkt.rtp.length > PAYLOAD_MAX || // payload过长
        (size_t)received != sizeof(rtp_header_t) + wire_pkt.rtp.length || // 报文长度不匹配
        wire_pkt.rtp.seq_num >= (1U << 30)) { // seq_num不合法
        errno = EBADMSG;
        return -1;
    }

    memcpy(pkt, &wire_pkt, (size_t)received);
    return received;
}

ssize_t rtp_recvfrom_timed(int sockfd, rtp_packet_t* pkt,
                           struct sockaddr* src_addr, socklen_t* addrlen,
                           const rtp_timer_t* timer) {
    if (timer == NULL) {
        errno = EINVAL;
        return -1;
    }

    while (1) {
        int wait_ms = rtp_timer_remaining_ms(timer);
        if (wait_ms < 0) return -1;
        if (wait_ms == 0) return 0;

        struct pollfd pollfd = {.fd = sockfd, .events = POLLIN};
        int ready = poll(&pollfd, 1, wait_ms);
        if (ready < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (ready == 0) return 0;
        if (pollfd.revents & POLLIN) {
            return rtp_recvfrom(sockfd, pkt, src_addr, addrlen);
        }
        if (pollfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            errno = EIO;
            return -1;
        }
    }
}
