#include "sr.h"
#include "transfer.h"

#include <errno.h>
#include <string.h>

enum { SR_FAST_RETRANSMIT_THRESHOLD = 3 };

typedef enum {
    SR_ACK_IGNORED,
    SR_ACK_LATER,
    SR_ACK_ADVANCED
} sr_ack_result_t;

// ACK(n) 只确认 DATA(n)。只有窗口头连续已确认时，才释放槽位并推进 base。
static sr_ack_result_t sr_apply_ack(send_window_t *window, uint8_t *acked,
                                    uint32_t seq) {
    uint32_t offset = rtp_seq_distance(window->base, seq);
    if (offset >= window->count) return SR_ACK_IGNORED;

    size_t index = (window->head + offset) % window->sndwnd;
    if (acked[index]) return SR_ACK_IGNORED;
    acked[index] = 1;
    if (offset != 0) return SR_ACK_LATER;

    while (window->count != 0 && acked[window->head]) {
        // 清掉确认标记，环形数组回收到这个位置时可以直接发送新包。
        acked[window->head] = 0;
        window->head = (window->head + 1) % window->sndwnd;
        window->count--;
        window->base = rtp_seq_next(window->base);
    }
    return SR_ACK_ADVANCED;
}

uint32_t sr_transfer(int sockfd, const struct sockaddr_in *peer,
                     FILE *input, size_t window_size,
                     uint32_t initial_seq) {
    send_window_t window;
    send_window_init(&window, window_size, initial_seq);
    uint8_t *acked = calloc(window_size, sizeof(*acked));
    if (acked == NULL) LOG_FATAL("calloc(SR ACK flags): %s\n", strerror(errno));

    int eof = 0;
    unsigned int later_acks = 0;
    rtp_timer_t progress_timer;
    while (!eof || window.count != 0) {
        fill_send_window(sockfd, peer, input, &window, &eof, &progress_timer);
        if (window.count == 0) break;

        struct sockaddr_in src;
        socklen_t src_len = sizeof(src);
        rtp_packet_t ack;
        ssize_t received = rtp_recvfrom_timed(
            sockfd, &ack, (struct sockaddr *)&src, &src_len, &progress_timer);
        if (received == 0) {
            // 整个窗口共用一个定时器，超时只补发尚未确认的包。
            resend_window(sockfd, peer, &window, acked);
        } else {
            if (received < 0) {
                if (errno == EBADMSG) continue;
                LOG_FATAL("rtp_recvfrom_timed(SR ACK): %s\n", strerror(errno));
            }
            if (!rtp_same_peer(&src, peer) || !rtp_checkpkt(&ack, RTP_ACK)) continue;

            sr_ack_result_t result = sr_apply_ack(&window, acked, ack.rtp.seq_num);
            if (result == SR_ACK_IGNORED) continue;
            if (result == SR_ACK_LATER) {
                // 达到阈值后停止计数，同一个 base 只提前补发一次。
                if (later_acks < SR_FAST_RETRANSMIT_THRESHOLD &&
                    ++later_acks == SR_FAST_RETRANSMIT_THRESHOLD) {
                    if (rtp_sendto(sockfd, &window.packets[window.head],
                                   (const struct sockaddr *)peer,
                                   sizeof(*peer)) < 0) {
                        LOG_FATAL("sendto(SR fast retransmission): %s\n",
                                  strerror(errno));
                    }
                }
                // 快速重传沿用原来的窗口截止时间。
                continue;
            }
            later_acks = 0;
        }
        // 只有超时重传或 base 前移才更新截止时间，窗口清空时停止等待。
        if (window.count != 0 && rtp_timer_start(&progress_timer, 100) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }
    }

    uint32_t fin_seq = window.next_seq;
    free(acked);
    send_window_destroy(&window);
    return fin_seq;
}

// SR Receiver 接收窗口里的一个缓存槽
typedef struct SrReceiveSlot {
    uint16_t length; // DATA 至少有一个字节，0 表示空槽。
    char payload[PAYLOAD_MAX];
} sr_receive_slot_t;

int sr_receive(int sockfd, const struct sockaddr_in *sender,
               FILE *output, size_t window_size, uint32_t initial_seq,
               uint32_t *fin_seq) {
    if (window_size > SIZE_MAX / sizeof(sr_receive_slot_t)) {
        LOG_FATAL("Invalid window size: %zu\n", window_size);
    }
    sr_receive_slot_t *slots = calloc(window_size, sizeof(*slots));
    if (slots == NULL) LOG_FATAL("calloc(SR receive window): %s\n", strerror(errno));

    uint32_t rcv_base = initial_seq;
    size_t head = 0;
    int fin_received = 0;
    rtp_timer_t inactivity_timer;
    if (rtp_timer_start(&inactivity_timer, 5000) < 0) {
        LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
    }

    while (1) {
        struct sockaddr_in src = {0};
        socklen_t src_len = sizeof(src);
        rtp_packet_t packet;
        ssize_t received = rtp_recvfrom_timed(
            sockfd, &packet, (struct sockaddr *)&src, &src_len, &inactivity_timer);
        if (received == 0) break;
        if (received < 0 && errno != EBADMSG) {
            LOG_FATAL("rtp_recvfrom_timed(SR DATA): %s\n", strerror(errno));
        }
        if (!rtp_same_peer(&src, sender)) continue;
        if (rtp_timer_start(&inactivity_timer, 5000) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }
        if (received < 0 || !rtp_checkpkt(&packet, 0)) continue;

        uint32_t seq = packet.rtp.seq_num;
        if (packet.rtp.flags == RTP_FIN && seq == rcv_base) {
            *fin_seq = seq;
            fin_received = 1;
            break;
        }
        if (packet.rtp.flags != 0 || packet.rtp.length == 0) continue;

        uint32_t offset = rtp_seq_distance(rcv_base, seq);
        if (offset >= window_size) {
            // 前一个窗口的包已经交付，重发该包的 ACK 以弥补 ACK 丢失。
            if (rtp_seq_distance(seq, rcv_base) <= window_size) {
                send_data_ack(sockfd, sender, seq);
            }
            continue;
        }

        size_t index = (head + offset) % window_size;
        if (slots[index].length == 0) {
            slots[index].length = packet.rtp.length;
            memcpy(slots[index].payload, packet.payload, packet.rtp.length);
        }

        // 缺口补齐后连续交付，每个分片只写一次。
        while (slots[head].length != 0) {
            size_t length = slots[head].length;
            if (fwrite(slots[head].payload, 1, length, output) != length) {
                LOG_FATAL("fwrite(): %s\n", strerror(errno));
            }
            slots[head].length = 0;
            head = (head + 1) % window_size;
            rcv_base = rtp_seq_next(rcv_base);
        }
        send_data_ack(sockfd, sender, seq);
    }

    free(slots);
    return fin_received;
}
