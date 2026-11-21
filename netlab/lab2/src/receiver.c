#include "rtp.h"
#include "util.h"

#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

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

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) LOG_FATAL("socket(): %s\n", strerror(errno));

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
    struct timeval synTimeout = {.tv_sec = 5, .tv_usec = 0};
    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &synTimeout,
                   sizeof(synTimeout)) < 0) {
        LOG_FATAL("setsockopt(SO_RCVTIMEO): %s\n", strerror(errno));
    }

    while (1) {
        senderAddrLen = sizeof(senderAddr);
        ssize_t received =
            rtp_recvfrom(sockfd, &rcv_pkt, (struct sockaddr *)&senderAddr,
                         &senderAddrLen);
        if (received < 0) {
            // 报文格式或长度不对
            if (errno == EBADMSG) continue;
            // 超时
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                LOG_DEBUG("Receiver: SYN timeout\n");
                close(sockfd);
                return 0;
            }
            LOG_FATAL("recvfrom(): %s\n", strerror(errno));
        }

        // 检查包的checksum和flags。
        if (rtp_checkpkt(&rcv_pkt, RTP_SYN)) {
            break;
        }
    }

    // 2.R-SYNACK
    uint32_t seq_num = rtp_seq_next(rcv_pkt.rtp.seq_num);
    rtp_packet_t snd_pkt = rtp_makepkt(seq_num, RTP_SYN | RTP_ACK, NULL, 0);
    rtp_sendto(sockfd, &snd_pkt, (struct sockaddr *)&senderAddr, senderAddrLen);

    // 3.S-ACK
    ssize_t received =
        rtp_recvfrom(sockfd, &rcv_pkt, (struct sockaddr *)&senderAddr,
                     &senderAddrLen);
    if (received >= 0 &&
        (!rtp_checkpkt(&rcv_pkt, RTP_ACK) ||
         rcv_pkt.rtp.seq_num != seq_num)) {
        errno = EBADMSG;
    }
    // TODO:
    // 成功收到，连接建立。
    // 100ms没收到,重传SYNACK or 退出

    /* ==========================  传输数据 ============================= */

    /* ==========================  终止连接 ============================= */

    LOG_DEBUG("Receiver: exiting...\n");
    close(sockfd);
    return 0;
}
