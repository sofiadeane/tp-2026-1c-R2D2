#ifndef KERNEL_MEMORY_H_
#define KERNEL_MEMORY_H_

#include <utils/hello.h>
#include <utils/utils.h>
#include <pthread.h>
#include <commons/string.h>

typedef struct {
    int pid;
    char* path;
    t_registros_cpu contexto;
    t_list* segmentos;
} t_proceso_km;

typedef struct {
    int id_segmento;
    uint32_t base;
    uint32_t limite;
} t_segmento;

typedef struct {
    uint32_t base;
    uint32_t limite;
} t_hueco;

extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;
extern char* scripts_basepath;
extern int instruction_delay;
extern t_list* procesos;
extern pthread_mutex_t mutex_procesos;
extern t_list* cpus_conectadas;
extern sem_t sem_cpus_libres;
extern t_list* lista_procesos;
extern t_list* lista_huecos;
extern char* allocation_strategy;

void obtener_config();
void atender_cliente(int socket_cliente, char* tipo_cliente);
t_hueco* encontrar_hueco(uint32_t tamano);
int crear_proceso(int pid, char* path);
int crear_segmento(int pid, int id_seg, uint32_t tamano);
void eliminar_segmento(int pid, int id_seg);
void finalizar_proceso(int pid);

#endif