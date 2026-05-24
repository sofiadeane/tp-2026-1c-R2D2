#ifndef KERNEL_MEMORY_H_
#define KERNEL_MEMORY_H_

#include <utils/hello.h>
#include <utils/utils.h>
#include <pthread.h>

typedef struct {
    int pid;
    char* path;
    t_registros_cpu contexto;
} t_proceso_km;

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;
extern char* scripts_basepath;
extern int instruction_delay;
extern t_list* procesos;
extern pthread_mutex_t mutex_procesos;

void obtener_config();
void atender_cliente(int socket_cliente, char* tipo_cliente);

#endif