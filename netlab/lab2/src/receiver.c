#include "rtp.h"
#include "util.h"

#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>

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


    
    /* ==========================  终止连接 ============================= */

    LOG_DEBUG("Receiver: exiting...\n");
    close(sockfd);
    return 0;
}
