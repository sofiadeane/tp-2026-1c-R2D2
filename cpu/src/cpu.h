#ifndef CPU_H
#define CPU_H


#include <utils/hello.h>
#include <utils/utils.h>
#include <stdint.h>
#include <commons/string.h>
#include <pthread.h>

extern char* ip_kscheduler;
extern char* puerto_kscheduler;
extern int socket_kscheduler;


extern char* ip_kmemory;
extern char* puerto_kmemory;
extern int socket_kmemory;


#define MAX_MS 16

typedef struct {
    int      socket;
    uint32_t tamanio;
    uint32_t base_fisica; // dónde empieza este Memory Stick en el espacio físico global
} t_info_ms;

extern t_info_ms lista_ms[MAX_MS];
extern int num_ms;

void conectar_memory_sticks(t_modulo mi_credencial);

extern char* puerto_kinterrupt;
extern int socket_interrupt;
extern volatile int hay_interrupcion;

extern int cpu_id;


void ciclo_cpu(void);
t_registros_cpu pedir_contexto(int pid);
void guardar_contexto(int pid, t_registros_cpu* contexto);
char* fetch(int pid, uint32_t pc);
uint32_t leer_reg(t_registros_cpu* ctx, char* nombre);
void escribir_reg(t_registros_cpu* ctx, char* nombre, uint32_t valor); 

void obtener_config(char* path_config);


extern uint32_t segment_max_size;
extern t_segmento tabla_segmentos[MAX_SEGMENTOS];
extern int num_segmentos;

bool traducir_direccion(uint32_t dir_logica, uint32_t tam, uint32_t* dir_fisica);
void enviar_segfault(int pid);
void leer_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* dest);
void escribir_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* src);


#endif