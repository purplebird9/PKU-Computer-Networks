#ifndef RTP_SR_H
#define RTP_SR_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// 发送函数返回 FIN 序号。接收函数收到 FIN 返回 1，静默超时返回 0。
uint32_t sr_transfer(int sockfd, const struct sockaddr_in *peer,
                     FILE *input, size_t window_size,
                     uint32_t initial_seq);

int sr_receive(int sockfd, const struct sockaddr_in *sender,
               FILE *output, size_t window_size, uint32_t initial_seq,
               uint32_t *fin_seq);

#endif
