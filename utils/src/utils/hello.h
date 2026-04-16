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

typedef struct {
    int socket;
    char* tipo;  // "CPU", "KERNEL", "SWAP", "MEMORY_STICK"
    int id;      // Para CPUs
    int tamanio; // Para Memory Sticks
} t_cliente;

typedef enum {
    CPU      = 1,
    KS       = 2,
    SWAP     = 3,
    MEMSTICK = 4
} t_modulo;

void saludar(char* quien);

int iniciar_servidor(int puerto);
int iniciar_servidor_kernel(char* puerto);
void obtener_config();
void* manejar_cliente(void* args);
void aceptar_conexiones(int socket_servidor);

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern int puerto_escucha;

#endif
