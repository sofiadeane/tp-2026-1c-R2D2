#ifndef KERNEL_MEMORY_H_
#define KERNEL_MEMORY_H_

#include <utils/hello.h>
#include <pthread.h>

void obtener_config();
void* manejar_cliente(void* args);
void aceptar_conexiones(int socket_servidor);

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;

#endif