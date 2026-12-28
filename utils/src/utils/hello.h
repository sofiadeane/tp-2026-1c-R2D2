#ifndef UTILS_HELLO_H_
#define UTILS_HELLO_H_

#include <utils/hello.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/socket.h>
#include <string.h>
#include <commons/log.h>
#include <netdb.h>
#include <unistd.h>
#include <commons/config.h>
#include <arpa/inet.h>

typedef enum {
    CPU      = 1,
    KS       = 2,
    SWAP     = 3,
    MEMSTICK = 4,
    IO       = 5,
    KM       = 6
} t_modulo;

void saludar(char* quien);

int iniciar_servidor(char* puerto);
void obtener_config();

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;

#endif
