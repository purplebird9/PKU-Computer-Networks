#include "transfer.h"

#include <errno.h>
#include <string.h>

void send_window_init(send_window_t *window, size_t sndwnd,
                      uint32_t initial_seq) {
    window->packets = calloc(sndwnd, sizeof(*window->packets));
    if (window->packets == NULL) {
        LOG_FATAL("calloc(send window): %s\n", strerror(errno));
    }
    window->sndwnd = sndwnd;
    window->head = 0;
    window->count = 0;
    window->base = initial_seq;
    window->next_seq = initial_seq;
}

void send_window_destroy(send_window_t *window) {
    free(window->packets);
    window->packets = NULL;
}

/*
 * 继续读取文件、按PAYLOAD_MAX分片，直到窗口填满或文件EOF。
 * 每个报文发送后缓存在环形数组中，用于超时重传。
 * 窗口从空变为非空时，立即为新的base启动100ms timer。
 */
void fill_send_window(int sockfd, const struct sockaddr_in *peer,
                      FILE *input, send_window_t *window, int *eof,
                      rtp_timer_t *progress_timer) {
    while (!*eof && window->count < window->sndwnd) {
        char payload[PAYLOAD_MAX];
        size_t length = fread(payload, 1, sizeof(payload), input);

        if (length == 0) { // 文件读完了
            if (ferror(input)) LOG_FATAL("fread(): %s\n", strerror(errno));
            *eof = 1;
            break;
        }

        // rtp_send()
        rtp_packet_t packet =
            rtp_makepkt(window->next_seq, 0, payload, length);
        if (rtp_sendto(sockfd, &packet, (const struct sockaddr *)peer,
                       sizeof(*peer)) < 0) {
            LOG_FATAL("sendto(DATA): %s\n", strerror(errno));
        }

        // 如果该包是窗口中的最老未ACK包，开始计时。
        if (window->count == 0 &&
            rtp_timer_start(progress_timer, 100) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }

        // 更新window
        size_t tail = (window->head + window->count) % window->sndwnd;
        window->packets[tail] = packet;
        window->count++;
        window->next_seq = rtp_seq_next(window->next_seq);

        // 短分片是文件最后一片；它仍需等待ACK才能结束TRANSFER。
        if (length < sizeof(payload)) {
            if (ferror(input)) LOG_FATAL("fread(): %s\n", strerror(errno));
            if (feof(input)) *eof = 1;
        }
    }
}

// GBN 重传整个窗口，SR 跳过已经单独确认的槽位。
void resend_window(int sockfd, const struct sockaddr_in *peer,
                   const send_window_t *window, const uint8_t *acked) {
    for (size_t offset = 0; offset < window->count; offset++) {
        size_t index = (window->head + offset) % window->sndwnd;
        if (acked != NULL && acked[index]) continue;
        if (rtp_sendto(sockfd, &window->packets[index],
                       (const struct sockaddr *)peer, sizeof(*peer)) < 0) {
            LOG_FATAL("sendto(DATA retransmission): %s\n", strerror(errno));
        }
    }
}

// GBN 传入下一个期望序号，SR 传入收到的 DATA 序号。
void send_data_ack(int sockfd, const struct sockaddr_in *sender,
                   uint32_t ack_seq) {
    rtp_packet_t ack = rtp_makepkt(ack_seq, RTP_ACK, NULL, 0);
    if (rtp_sendto(sockfd, &ack, (const struct sockaddr *)sender,
                   sizeof(*sender)) < 0) {
        LOG_FATAL("sendto(DATA ACK): %s\n", strerror(errno));
    }
}
