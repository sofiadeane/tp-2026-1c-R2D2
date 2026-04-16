#ifndef KERNEL_MEMORY_H
#define KERNEL_MEMORY_H

#include <utils/hello.h>
#include <pthread.h>

typedef struct {
    int socket;
    char* tipo;  // "CPU", "KERNEL", "SWAP", "MEMORY_STICK"
    int id;      // Para CPUs
    int tamanio; // Para Memory Sticks
} t_cliente;

void obtener_config();
void* manejar_cliente(void* args);
void aceptar_conexiones(int socket_servidor);

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;

#endif