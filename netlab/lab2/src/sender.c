#include "rtp.h"
#include "util.h"

#include <arpa/inet.h>     // 提供 inet_pton, inet_ntoa 等 IP 转换函数
#include <netinet/in.h>    // 提供 struct sockaddr_in, INADDR_ANY, htons 等
#include <sys/socket.h>    // 提供 socket, bind, struct sockaddr 等
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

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
    rtp_sendto(sock, &snd_pkt, (struct sockaddr *)&dstAddr, dstAddrLen);

    // 2.R-SYNACK
    ssize_t received =rtp_recvfrom(sock, &rcv_pkt, (struct sockaddr *)&dstAddr,&dstAddrLen);    
    // TODO:如果报文发送方在等待100ms之后仍然没有收到对方的确认报文，则重传之前发送的报文。如果尝试次数超过了预设上限（设置得足够大即可，例如50），则报文的发送方可以直接退出。

    // 3.S-ACK
    seq_num = (rcv_pkt.rtp.seq_num + 1) % (1U << 30); // seq溢出回绕
    snd_pkt = rtp_makepkt(seq_num, RTP_ACK, NULL, 0);
    rtp_sendto(sock, &snd_pkt, (struct sockaddr *)&dstAddr, dstAddrLen);    
    // 由于第三次握手不需要被再次确认，Sender可以等待一定时间（例如2s）来确认Receiver是否收到第三次握手。
    while(timer()<2){
        // 如果等待期间Sender再次收到SYNACK报文，说明Receiver还没有收到第三次握手，则Sender需要再次发送。
        rtp_sendto();
        // 如果等待中Sender没有再次收到SYNACK报文，则可以认为连接已经建立，Sender可以进入传输数据的阶段。
    }


    /* ==========================  传输数据 ============================= */

    /* ==========================  终止连接 ============================= */
    LOG_DEBUG("Sender: exiting...\n");
    close(sock);
    return 0;
}
