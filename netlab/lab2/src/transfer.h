#ifndef RTP_TRANSFER_H
#define RTP_TRANSFER_H

#include "util.h"

/*
 * 发送窗口。packets是环形数组，head指向base对应的报文，
 * count是已发送但尚未移出窗口的报文数。始终保持：
 *
 *     已发送且在窗口内的序号范围 = [base, next_seq)
 *     count          = base到next_seq的30-bit模距离
 */
typedef struct SendWindow {
    rtp_packet_t *packets;
    size_t sndwnd;
    size_t head;
    size_t count;
    uint32_t base;
    uint32_t next_seq;
} send_window_t;

void send_window_init(send_window_t *window, size_t sndwnd,
                      uint32_t initial_seq);
void send_window_destroy(send_window_t *window);
void fill_send_window(int sockfd, const struct sockaddr_in *peer,
                      FILE *input, send_window_t *window, int *eof,
                      rtp_timer_t *progress_timer);
void resend_window(int sockfd, const struct sockaddr_in *peer,
                   const send_window_t *window, const uint8_t *acked);
void send_data_ack(int sockfd, const struct sockaddr_in *sender,
                   uint32_t ack_seq);

#endif
