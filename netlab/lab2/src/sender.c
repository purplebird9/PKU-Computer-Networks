#include "rtp.h"
#include "util.h"

#include <arpa/inet.h>     // 提供 inet_pton, inet_ntoa 等 IP 转换函数
#include <netinet/in.h>    // 提供 struct sockaddr_in, INADDR_ANY, htons 等
#include <sys/socket.h>    // 提供 socket, bind, struct sockaddr 等
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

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

static void send_window_init(send_window_t *window, size_t sndwnd,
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

static void send_window_destroy(send_window_t *window) {
    free(window->packets);
    window->packets = NULL;
}

/*
 * 继续读取文件、按PAYLOAD_MAX分片，直到窗口填满或文件EOF。
 * 每个报文发送后缓存在环形数组中，用于超时重传。
 * 窗口从空变为非空时，立即为新的base启动100ms timer。
 */
static void fill_send_window(int sockfd, const struct sockaddr_in *peer,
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
static void resend_window(int sockfd, const struct sockaddr_in *peer,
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
static uint32_t gbn_transfer(int sockfd, const struct sockaddr_in *peer,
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

// ACK(n) 只确认 DATA(n)。只有窗口头连续已确认时，才释放槽位并推进 base。
static int sr_apply_ack(send_window_t *window, uint8_t *acked, uint32_t seq) {
    uint32_t offset = rtp_seq_distance(window->base, seq);
    if (offset >= window->count) return 0;

    size_t index = (window->head + offset) % window->sndwnd;
    acked[index] = 1;
    if (offset != 0) return 0;

    while (window->count != 0 && acked[window->head]) {
        // 清掉确认标记，环形数组回收到这个位置时可以直接发送新包。
        acked[window->head] = 0;
        window->head = (window->head + 1) % window->sndwnd;
        window->count--;
        window->base = rtp_seq_next(window->base);
    }
    return 1;
}

static uint32_t sr_transfer(int sockfd, const struct sockaddr_in *peer,
                            FILE *input, size_t window_size,
                            uint32_t initial_seq) {
    send_window_t window;
    send_window_init(&window, window_size, initial_seq);
    uint8_t *acked = calloc(window_size, sizeof(*acked));
    if (acked == NULL) LOG_FATAL("calloc(SR ACK flags): %s\n", strerror(errno));

    int eof = 0;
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
            if (!rtp_same_peer(&src, peer) || !rtp_checkpkt(&ack, RTP_ACK) ||
                !sr_apply_ack(&window, acked, ack.rtp.seq_num)) {
                continue;
            }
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

// FIN_WAIT：每轮发送同一个 FIN，并等待 100ms。
static void sender_finish(int sockfd, const struct sockaddr_in *peer,
                          uint32_t fin_seq, int max_attempts) {
    rtp_packet_t fin = rtp_makepkt(fin_seq, RTP_FIN, NULL, 0);
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        if (rtp_sendto(sockfd, &fin, (const struct sockaddr *)peer,
                       sizeof(*peer)) < 0) {
            LOG_FATAL("sendto(FIN): %s\n", strerror(errno));
        }

        rtp_timer_t timer;
        if (rtp_timer_start(&timer, 100) < 0) {
            LOG_FATAL("rtp_timer_start(FIN): %s\n", strerror(errno));
        }

        while (1) {
            struct sockaddr_in src;
            socklen_t src_len = sizeof(src);
            rtp_packet_t packet;
            ssize_t received = rtp_recvfrom_timed(
                sockfd, &packet, (struct sockaddr *)&src, &src_len, &timer);
            if (received == 0) break; // 超时后进入下一轮重传。
            if (received < 0) {
                if (errno == EBADMSG) continue;
                LOG_FATAL("rtp_recvfrom_timed(FINACK): %s\n", strerror(errno));
            }
            // 只接受当前对端对这个 FIN 的确认。
            if (rtp_same_peer(&src, peer) && packet.rtp.seq_num == fin_seq &&
                rtp_checkpkt(&packet, RTP_FIN | RTP_ACK)) {
                return;
            }
        }
    }
    LOG_FATAL("Sender: failed to receive FINACK after %d attempts\n",
              max_attempts);
}

int main(int argc, char **argv) {
    if (argc != 6) {
        LOG_FATAL("Usage: ./sender [receiver ip] [receiver port] [file path] "
                  "[window size] [mode]\n");
    }

    // your code here

    // Initialize receiver address
    const char *receiver_ip = argv[1];
    char *port_end;
    errno = 0;
    // strtol可以同时检测非数字字符、数值溢出和越界端口。
    long receiver_port = strtol(argv[2], &port_end, 10); //10:十进制
    if (errno != 0 || argv[2][0] == '\0' || *port_end != '\0' ||
        receiver_port <= 0 || receiver_port > UINT16_MAX) { //65536
        LOG_FATAL("Invalid receiver port: %s\n", argv[2]);
    }

    int sock;
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) LOG_FATAL("socket(): %s\n", strerror(errno));

    struct sockaddr_in dstAddr;
    memset(&dstAddr, 0, sizeof(dstAddr));  // dstAddr is the receiver's location in the network
    dstAddr.sin_family = AF_INET;
    if (inet_pton(AF_INET, receiver_ip, &dstAddr.sin_addr) != 1) {
        LOG_FATAL("Invalid receiver IPv4 address: %s\n", receiver_ip);
    }
    dstAddr.sin_port = htons((uint16_t)receiver_port);
    socklen_t dstAddrLen = sizeof(dstAddr);

    /* ==========================  建立连接 ============================= */
    // 1.S-SYN
    uint32_t seq_num = 0;
    rtp_packet_t snd_pkt,rcv_pkt;

    //设置seq_num为一个随机的int值，记为x。
    srand((unsigned int)time(NULL) ^ (unsigned int)getpid());
    seq_num = (uint32_t)rand() % (1U << 30);

    snd_pkt=rtp_makepkt(seq_num, RTP_SYN, NULL, 0);

    // 2.R-SYNACK
    // 每次发送SYN后最多等待100ms，超时则重传，最多发50次。
    const int max_attempts = 50;
    // Receiver必须回复seq=x+1的SYNACK；rtp_seq_next会处理30-bit回绕。
    const uint32_t expected_seq = rtp_seq_next(seq_num);
    int synack_received = 0;
    // 外层循环表示发送次数：每轮发一次SYN，并创建新的100ms等待窗口。
    for (int attempt = 1; attempt <= max_attempts && !synack_received;
         attempt++) {

        // 发送一次SYN
        if (rtp_sendto(sock, &snd_pkt, (struct sockaddr *)&dstAddr,
                       dstAddrLen) < 0) {
            LOG_FATAL("sendto(SYN): %s\n", strerror(errno));
        }

        // start_timer()
        rtp_timer_t timer;
        if (rtp_timer_start(&timer, 100) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }

        // 内层循环处理本轮100ms内可能到达的多个datagram。
        while (1) {
            struct sockaddr_in srcAddr;
            socklen_t srcAddrLen = sizeof(srcAddr);
            // 返回>0表示收到结构合法的包；0表示deadline到期；-1表示错误。
            ssize_t received =
                rtp_recvfrom_timed(sock, &rcv_pkt,
                                   (struct sockaddr *)&srcAddr, &srcAddrLen,
                                   &timer);

            // 100ms timeout，跳出内层循环，由外层循环重传SYN。                       
            if (received == 0) break;

            if (received < 0) {
                // EBADMSG表示报文结构或长度错误；丢弃后继续使用原deadline等待。
                if (errno == EBADMSG) continue;
                LOG_FATAL("rtp_recvfrom_timed(SYNACK): %s\n",
                          strerror(errno));
            }
            // 只接受目标Receiver发来的包，防止其他UDP发送者干扰握手。
            if (srcAddr.sin_addr.s_addr != dstAddr.sin_addr.s_addr ||
                srcAddr.sin_port != dstAddr.sin_port) {
                continue;
            }
            // 同时校验checksum、SYN|ACK flags和期望序号x+1。
            if (rtp_checkpkt(&rcv_pkt, RTP_SYN | RTP_ACK) &&
                rcv_pkt.rtp.seq_num == expected_seq) {
                synack_received = 1;
                break;
            }
        }
    }
    // 50次发送后仍未收到合法SYNACK，认为连接无法建立。
    if (!synack_received) {
        LOG_FATAL("Sender: failed to receive SYNACK after 50 attempts, "
                  "exiting...\n");
    }

    // 3.S-ACK
    seq_num = expected_seq;
    snd_pkt = rtp_makepkt(seq_num, RTP_ACK, NULL, 0);
    if (rtp_sendto(sock, &snd_pkt, (struct sockaddr *)&dstAddr,
                   dstAddrLen) < 0) {
        LOG_FATAL("sendto(ACK): %s\n", strerror(errno));
    }

    // 由于第三次握手没有第四次确认，Sender在固定2s窗口内监听重复SYNACK。
    rtp_timer_t confirmation_timer;
    if (rtp_timer_start(&confirmation_timer, 2000) < 0) {
        LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
    }
    while (1) {
        struct sockaddr_in srcAddr;
        socklen_t srcAddrLen = sizeof(srcAddr);
        // deadline到期返回0，表示2s内没有需要处理的重复SYNACK。
        ssize_t received =
            rtp_recvfrom_timed(sock, &rcv_pkt,
                               (struct sockaddr *)&srcAddr, &srcAddrLen,
                               &confirmation_timer);
        if (received == 0) break;
        if (received < 0) {
            if (errno == EBADMSG) continue;
            LOG_FATAL("rtp_recvfrom_timed(SYNACK): %s\n",
                      strerror(errno));
        }

        // 只有来自目标Receiver、checksum/flags/序号都正确的重复SYNACK才会触发ACK重传。
        // 重传ACK不重置2s deadline，避免对端持续重发导致Sender永不退出。
        if (srcAddr.sin_addr.s_addr == dstAddr.sin_addr.s_addr &&
            srcAddr.sin_port == dstAddr.sin_port &&
            rtp_checkpkt(&rcv_pkt, RTP_SYN | RTP_ACK) &&
            rcv_pkt.rtp.seq_num == expected_seq) {
            if (rtp_sendto(sock, &snd_pkt, (struct sockaddr *)&dstAddr,
                           dstAddrLen) < 0) {
                LOG_FATAL("sendto(ACK): %s\n", strerror(errno));
            }
        }
    }
    // 如果等待中Sender没有再次收到SYNACK报文，则可以认为连接已经建立，Sender可以进入传输数据的阶段。



    /* ==========================  传输数据 ============================= */
    
    // mode和window size都使用完整字符串解析，避免atoi把非法字符串静默解释为0。
    char *mode_end;
    errno = 0;
    long parsed_mode = strtol(argv[5], &mode_end, 10);
    if (errno != 0 || argv[5][0] == '\0' || *mode_end != '\0' ||
        parsed_mode < RTP_MODE_GBN || parsed_mode > RTP_MODE_SR) {
        LOG_FATAL("Invalid mode: %s\n", argv[5]);
    }
    int mode = (int)parsed_mode;

    char *window_end;
    errno = 0;
    unsigned long long parsed_window = strtoull(argv[4], &window_end, 10);
    if (errno != 0 || argv[4][0] == '\0' || *window_end != '\0' ||
        parsed_window == 0 || parsed_window >= (1ULL << 30) ||
        parsed_window > SIZE_MAX / sizeof(rtp_packet_t) ||
        (RTP_IS_SR(mode) && parsed_window > (1ULL << 29))) {
        LOG_FATAL("Invalid window size: %s\n", argv[4]);
    }
    size_t window_size = (size_t)parsed_window;

    FILE *input = fopen(argv[3], "rb");
    if (input == NULL) {
        LOG_FATAL("fopen(%s): %s\n", argv[3], strerror(errno));
    }


    if (RTP_IS_GBN(mode)) {
        seq_num = gbn_transfer(sock, &dstAddr, input, window_size,
                               expected_seq);
    }  
    else if (RTP_IS_SR(mode)) {
        seq_num = sr_transfer(sock, &dstAddr, input, window_size, expected_seq);
    }
    if (fclose(input) != 0) {
        LOG_FATAL("fclose(%s): %s\n", argv[3], strerror(errno));
    }

    // TRANSFER结束后，next_seq正是状态机进入FIN_WAIT时的finSeq。
    LOG_DEBUG("Transfer complete, FIN sequence number: %u\n", seq_num);


    /* ==========================  终止连接 ============================= */
    // 文件发送完毕且数据全部确认后，用下一个序号发送 FIN。
    sender_finish(sock, &dstAddr, seq_num, max_attempts);
    LOG_DEBUG("Sender: exiting...\n");
    close(sock);
    return 0;
}
