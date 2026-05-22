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


extern char* ip_memorystick;
extern char* puerto_memorystick;
extern int socket_memorystick;

extern char* puerto_kinterrupt;
extern int socket_interrupt;
extern volatile int hay_interrupcion;

extern int cpu_id;

typedef struct {
    uint32_t pc;
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
    uint32_t si;
    uint32_t di;

    uint8_t ax;
    uint8_t bx;
    uint8_t cx;
    uint8_t dx;
} t_registros_cpu;

void ciclo_cpu(void);
t_registros_cpu pedir_contexto(int pid);
void guardar_contexto(int pid, t_registros_cpu* contexto);
char* fetch(int pid, uint32_t pc);
uint32_t leer_reg(t_registros_cpu* ctx, char* nombre);
void escribir_reg(t_registros_cpu* ctx, char* nombre, uint32_t valor); 

void obtener_config(char* path_config);


#endif