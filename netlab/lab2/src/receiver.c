#include "rtp.h"
#include "util.h"

#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>

// GBN 传入下一个期望序号，SR 传入收到的 DATA 序号。
static void send_data_ack(int sockfd, const struct sockaddr_in *sender,
                         uint32_t ack_seq) {
    rtp_packet_t ack = rtp_makepkt(ack_seq, RTP_ACK, NULL, 0);
    if (rtp_sendto(sockfd, &ack, (const struct sockaddr *)sender,
                   sizeof(*sender)) < 0) {
        LOG_FATAL("sendto(DATA ACK): %s\n", strerror(errno));
    }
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
static int gbn_receive(int sockfd, const struct sockaddr_in *sender,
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

// SR Receiver 接收窗口里的一个缓存槽
typedef struct SrReceiveSlot {
    uint16_t length; // DATA 至少有一个字节，0 表示空槽。
    char payload[PAYLOAD_MAX];
} sr_receive_slot_t;

static int sr_receive(int sockfd, const struct sockaddr_in *sender,
                      FILE *output, size_t window_size, uint32_t initial_seq,
                      uint32_t *fin_seq) {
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

// SHUT：回复 FINACK，并等待连续 2 秒没有收到同序号的有效 FIN。
static void receiver_finish(int sockfd, const struct sockaddr_in *peer,
                            uint32_t fin_seq) {
    rtp_packet_t finack = rtp_makepkt(fin_seq, RTP_FIN | RTP_ACK, NULL, 0);
    while (1) {
        if (rtp_sendto(sockfd, &finack, (const struct sockaddr *)peer,
                       sizeof(*peer)) < 0) {
            LOG_FATAL("sendto(FINACK): %s\n", strerror(errno));
        }

        rtp_timer_t timer;
        if (rtp_timer_start(&timer, 2000) < 0) {
            LOG_FATAL("rtp_timer_start(SHUT): %s\n", strerror(errno));
        }

        while (1) {
            struct sockaddr_in src;
            socklen_t src_len = sizeof(src);
            rtp_packet_t packet;
            ssize_t received = rtp_recvfrom_timed(
                sockfd, &packet, (struct sockaddr *)&src, &src_len, &timer);
            if (received == 0) return;
            if (received < 0) {
                if (errno == EBADMSG) continue;
                LOG_FATAL("rtp_recvfrom_timed(FIN): %s\n", strerror(errno));
            }
            // 重复 FIN 可能意味着 FINACK 丢失，重发后重新计时。
            if (rtp_same_peer(&src, peer) && packet.rtp.seq_num == fin_seq &&
                rtp_checkpkt(&packet, RTP_FIN)) {
                break;
            }
        }
    }
}

int main(int argc, char **argv) {
    if (argc != 5) {
        LOG_FATAL("Usage: ./receiver [listen port] [file path] [window size] "
                  "[mode]\n");
    }

    // your code here

    // Initialize
    char *port_end;
    errno = 0;
    long listen_port = strtol(argv[1], &port_end, 10);
    if (errno != 0 || argv[1][0] == '\0' || *port_end != '\0' ||
        listen_port <= 0 || listen_port > UINT16_MAX) {
        LOG_FATAL("Invalid listen port: %s\n", argv[1]);
    }

    // 创建IPv4 UDP socket。UDP没有listen/accept，绑定后直接用recvfrom接收报文。
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) LOG_FATAL("socket(): %s\n", strerror(errno));

    // INADDR_ANY表示接收发往本机任意网卡、指定端口的UDP datagram。
    struct sockaddr_in listenAddr;
    memset(&listenAddr, 0, sizeof(listenAddr));
    listenAddr.sin_family = AF_INET;
    listenAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    listenAddr.sin_port = htons((uint16_t)listen_port);
    if (bind(sockfd, (struct sockaddr *)&listenAddr, sizeof(listenAddr)) < 0) {
        LOG_FATAL("bind(): %s\n", strerror(errno));
    }

    /* ==========================  建立连接 ============================= */
    // 1.S-SYN
    rtp_packet_t rcv_pkt;
    struct sockaddr_in senderAddr;// 待填入的sender地址
    socklen_t senderAddrLen;

    // 如果Receiver在5s内没有收到Sender发送的SYN报文，则直接退出。
    rtp_timer_t syn_timer;
    // start_timer()
    if (rtp_timer_start(&syn_timer, 5000) < 0) {
        LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
    }
    while (1) {
        senderAddrLen = sizeof(senderAddr);
        // 返回>0表示收到结构合法的包；0表示5s deadline到期；-1表示错误。
        ssize_t received =
            rtp_recvfrom_timed(sockfd, &rcv_pkt,
                               (struct sockaddr *)&senderAddr,
                               &senderAddrLen, &syn_timer);
        // 5s内始终没有收到合法SYN，直接退出
        if (received == 0) {
            LOG_DEBUG("Receiver: SYN timeout\n");
            close(sockfd);
            return 0;
        }
        if (received < 0) {
            // EBADMSG表示报文格式、长度或序号范围错误；丢弃后继续使用原deadline。
            if (errno == EBADMSG) continue;
            LOG_FATAL("rtp_recvfrom_timed(SYN): %s\n", strerror(errno));
        }

        // 收到合法SYN
        if (rtp_checkpkt(&rcv_pkt, RTP_SYN)) {
            break;
        }
    }

    // 2.R-SYNACK
    uint32_t seq_num = rtp_seq_next(rcv_pkt.rtp.seq_num);
    rtp_packet_t snd_pkt = rtp_makepkt(seq_num, RTP_SYN | RTP_ACK, NULL, 0);

    // 3.S-ACK：发送SYNACK后最多等待100ms，超时则重传SYNACK，最多发50次。
    const int max_attempts = 50;
    int ack_received = 0;
    // 外层循环控制SYNACK发送次数；每轮都有独立的100ms等待窗口。
    for (int attempt = 1; attempt <= max_attempts && !ack_received;
         attempt++) {
        // 第一轮是正常发送，后续轮次是上一轮超时后的重传。
        if (rtp_sendto(sockfd, &snd_pkt, (struct sockaddr *)&senderAddr,
                       senderAddrLen) < 0) {
            LOG_FATAL("sendto(SYNACK): %s\n", strerror(errno));
        }

        // start_timer()
        rtp_timer_t ack_timer;
        if (rtp_timer_start(&ack_timer, 100) < 0) {
            LOG_FATAL("rtp_timer_start(): %s\n", strerror(errno));
        }

        // 内层循环处理本轮deadline前到达的所有datagram。
        while (1) {
            struct sockaddr_in srcAddr;
            socklen_t srcAddrLen = sizeof(srcAddr);
            ssize_t received =
                rtp_recvfrom_timed(sockfd, &rcv_pkt,
                                   (struct sockaddr *)&srcAddr, &srcAddrLen,
                                   &ack_timer);

            // 100ms timeout，跳出内层循环，下一轮重传SYNACK。
            if (received == 0) break;
            if (received < 0) {
                // 格式错误的包直接丢弃，不重置本轮deadline。
                if (errno == EBADMSG) continue;
                LOG_FATAL("rtp_recvfrom_timed(ACK): %s\n",
                          strerror(errno));
            }
            // ACK必须来自最初发送SYN的同一个IP和UDP端口。
            if (srcAddr.sin_addr.s_addr != senderAddr.sin_addr.s_addr ||
                srcAddr.sin_port != senderAddr.sin_port) {
                continue;
            }
            // checksum、ACK flag和序号x+1全部正确时，三次握手才算完成。
            if (rtp_checkpkt(&rcv_pkt, RTP_ACK) &&
                rcv_pkt.rtp.seq_num == seq_num) {
                ack_received = 1;
                break;
            }
        }
    }
    // 50次SYNACK后仍未收到合法ACK，认为Sender已断开或网络不可用。
    if (!ack_received) {
        LOG_FATAL("Receiver: failed to receive ACK after 50 attempts, "
                  "exiting...\n");
    }

    /* ==========================  传输数据 ============================= */
    // 使用完整字符串解析，避免atoi把非法输入静默转换为0（GBN）。
    char *mode_end;
    errno = 0;
    long parsed_mode = strtol(argv[4], &mode_end, 10);
    if (errno != 0 || argv[4][0] == '\0' || *mode_end != '\0' ||
        parsed_mode < RTP_MODE_GBN || parsed_mode > RTP_MODE_SR) {
        LOG_FATAL("Invalid mode: %s\n", argv[4]);
    }
    int mode = (int)parsed_mode;

    char *window_end;
    errno = 0;
    unsigned long long rcvwnd = strtoull(argv[3], &window_end, 10); //接收窗口，GBN不需要
    if (errno != 0 || argv[3][0] == '\0' || *window_end != '\0' ||
        rcvwnd == 0 || rcvwnd >= (1ULL << 30) ||
        (RTP_IS_SR(mode) && (rcvwnd > (1ULL << 29) ||
                             rcvwnd > SIZE_MAX / sizeof(sr_receive_slot_t)))) {
        LOG_FATAL("Invalid window size: %s\n", argv[3]);
    }
    
    FILE *output = fopen(argv[2], "wb");
    if (output == NULL) {
        LOG_FATAL("fopen(%s): %s\n", argv[2], strerror(errno));
    }

    uint32_t fin_seq;
    int fin_received = 0;
    if (RTP_IS_GBN(mode))
    {
        fin_received = gbn_receive(sockfd, &senderAddr, output, seq_num, &fin_seq);
    }
    else if (RTP_IS_SR(mode))
    {
        fin_received = sr_receive(sockfd, &senderAddr, output, (size_t)rcvwnd,
                                  seq_num, &fin_seq);
    }
    if (fclose(output) != 0) {
        LOG_FATAL("fclose(%s): %s\n", argv[2], strerror(errno));
    }

    if (!fin_received) {
        // ESTAB状态连续5s没有报文，按状态图直接进入CLOSED。
        LOG_DEBUG("Receiver: data transfer timeout\n");
        close(sockfd);
        return 0;
    }

    // TRANSFER已消费合法FIN；保存序号供后续SHUT阶段发送FINACK。
    seq_num = fin_seq;
    LOG_DEBUG("Transfer complete, FIN sequence number: %u\n", seq_num);


    /* ==========================  终止连接 ============================= */
    receiver_finish(sockfd, &senderAddr, fin_seq);
    LOG_DEBUG("Receiver: exiting...\n");
    close(sockfd);
    return 0;
}
