#include "gbn.h"
#include "transfer.h"

#include <errno.h>
#include <string.h>

/*
 * GBN ACK推进窗口：
 * GBN的ACK(a)累积确认，表示Receiver下一个期待的序号为a。
 * 只有a在(base,next_seq]中才能推进窗口。
 * 距离为0是重复ACK；距离大于count则是过时ACK或确认了尚未发送的数据，均忽略。
 */
static int gbn_apply_ack(send_window_t *window, uint32_t ack_seq) {
    uint32_t acked = rtp_seq_distance(window->base, ack_seq);
    if (acked == 0 || (size_t)acked > window->count) return 0;

    window->head =
        (window->head + (size_t)acked) % window->sndwnd;
    window->count -= (size_t)acked;
    window->base = ack_seq;
    return 1;
}

/*
 * GBN的TRANSFER状态事件循环：
 *
 * 1. 窗口有空位且文件未EOF：发送DATA(next_seq)，再递增next_seq；
 * 2. 收到有效累积ACK：令base=ACK序号，并重启100ms定时器；
 * 3. 收到损坏、重复或超出(base,next_seq]的ACK：忽略且不重置定时器；
 * 4. 100ms内base没有前进且窗口非空：重传整个[base,next_seq)；
 * 5. EOF且base==next_seq：TRANSFER结束，返回FIN的序号next_seq。
 */
uint32_t gbn_transfer(int sockfd, const struct sockaddr_in *peer,
                      FILE *input, size_t window_size,
                      uint32_t initial_seq) {
    send_window_t window;
    send_window_init(&window, window_size, initial_seq);

    int eof = 0;
    rtp_timer_t progress_timer;

    while (!eof || window.count != 0) {
        fill_send_window(sockfd, peer, input, &window, &eof,
                        &progress_timer);
        if (window.count == 0) break; // 空文件，或EOF且所有数据已确认。

        struct sockaddr_in src_addr;
        socklen_t src_addr_len = sizeof(src_addr);
        rtp_packet_t ack_packet;
        ssize_t received =
            rtp_recvfrom_timed(sockfd, &ack_packet,
                               (struct sockaddr *)&src_addr, &src_addr_len,
                               &progress_timer);

        if (received == 0) {
            // 超时表示窗口100ms没有前进，重传整个未确认窗口。
            resend_window(sockfd, peer, &window, NULL);
            if (rtp_timer_start(&progress_timer, 100) < 0) {
                LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
            }
            continue;
        }

        if (received < 0) {
            // 结构错误的ACK不是新进展，不重置deadline。
            if (errno == EBADMSG) continue;
            LOG_FATAL("rtp_recvfrom_timed(DATA ACK): %s\n",
                      strerror(errno));
        }

        if (!rtp_same_peer(&src_addr, peer)) continue;
        if (!rtp_checkpkt(&ack_packet, RTP_ACK)) continue;

        if (gbn_apply_ack(&window, ack_packet.rtp.seq_num)) {
            // 只有base真正前进才重启“无进展”定时器。
            if (window.count != 0 &&
                rtp_timer_start(&progress_timer, 100) < 0) {
                LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
            }
        }
    }

    uint32_t fin_seq = window.next_seq;
    send_window_destroy(&window);
    return fin_seq;
}

/*
 * GBN ESTAB状态的数据接收循环。
 *
 * next_seq表示Receiver当前唯一可以按序写入文件的DATA序号：
 *
 * 1. DATA.seq == next_seq：
 *      写入payload，next_seq递增，并发送累计ACK(next_seq)；
 * 2. DATA.seq != next_seq：
 *      GBN Receiver的接收窗口逻辑大小为1，不缓存乱序或重复包；
 *      统一丢弃payload，并重发累积ACK(next_seq)；
 * 3. checksum/flags错误或来自其他地址：
 *      直接丢弃，不发送ACK；
 * 4. FIN.seq == next_seq：
 *      TRANSFER结束，返回1并把FIN序号写入fin_seq，交给后续SHUT状态；
 * 5. 当前Sender连续5s没有任何datagram：
 *      返回0，调用者关闭连接。
 */
int gbn_receive(int sockfd, const struct sockaddr_in *sender,
                FILE *output, uint32_t initial_seq,
                uint32_t *fin_seq) {
    uint32_t next_seq = initial_seq;
    // timer: sender连续5s不发数据
    rtp_timer_t inactivity_timer;
    if (rtp_timer_start(&inactivity_timer, 5000) < 0) {
        LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
    }

    while (1) {
        struct sockaddr_in src_addr;
        socklen_t src_addr_len = sizeof(src_addr);
        rtp_packet_t packet;
        ssize_t received =
            rtp_recvfrom_timed(sockfd, &packet,
                               (struct sockaddr *)&src_addr, &src_addr_len,
                               &inactivity_timer);

        if (received == 0) {
            // 5.Sender timeout, 从ESTAB进入CLOSED。
            return 0;
        }

        if (received < 0) {
            // 不合法, start_timer(),忽略
            if (errno == EBADMSG) {
                if (rtp_same_peer(&src_addr, sender) &&
                    rtp_timer_start(&inactivity_timer, 5000) < 0) {
                    LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
                }
                continue;
            }
            LOG_FATAL("rtp_recvfrom_timed(DATA): %s\n", strerror(errno));
        }

        // 其他UDP sender，忽略, 不重置timer
        if (!rtp_same_peer(&src_addr, sender)) continue;

        // Sender的合法报文，start_timer()
        if (rtp_timer_start(&inactivity_timer, 5000) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }

        // 3.corrupted，忽略
        if (!rtp_checkpkt(&packet, 0)) continue;
        // 4.收到FIN
        if (packet.rtp.flags == RTP_FIN) {
            if (packet.rtp.seq_num == next_seq) {
                *fin_seq = packet.rtp.seq_num;
                return 1;
            }
            continue;
        }
        // 收到DATA，flags必须为0，而且必须实际携带至少一个字节。
        if (packet.rtp.flags != 0 || packet.rtp.length == 0) continue;

        // 1. DATA.seq != next_seq, 发送ACK(next_seq)并丢弃payload
        if (packet.rtp.seq_num != next_seq) {
            send_data_ack(sockfd, sender, next_seq);
            continue;
        }

        // 2. DATA.seq == next_seq, 发送ACK(next_seq+1)并写入文件
        size_t written =
            fwrite(packet.payload, 1, packet.rtp.length, output);
        if (written != packet.rtp.length) {
            LOG_FATAL("fwrite(): %s\n", strerror(errno));
        }
        next_seq = rtp_seq_next(next_seq);
        send_data_ack(sockfd, sender, next_seq);
    }
}
