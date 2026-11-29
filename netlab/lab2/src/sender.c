#include "gbn.h"
#include "rtp.h"
#include "sr.h"
#include "util.h"

#include <arpa/inet.h>     // 提供 inet_pton, inet_ntoa 等 IP 转换函数
#include <netinet/in.h>    // 提供 struct sockaddr_in, INADDR_ANY, htons 等
#include <sys/socket.h>    // 提供 socket, bind, struct sockaddr 等
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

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
