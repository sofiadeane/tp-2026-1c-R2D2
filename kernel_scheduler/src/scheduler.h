#ifndef KERNEL_H
#define KERNEL_H


#include <utils/hello.h>
#include <utils/utils.h>

typedef enum {
    NEW,
    READY,
    EXEC,
    BLOCK,
    SUSP_READY,
    SUSP_BLOCK,
    EXIT
} t_estado;

typedef struct {
    uint32_t pid;
    t_estado estado;
    int prioridad;
    uint32_t program_counter;
    int socket_cpu_asignada;
    time_t tiempo_inicio_exec;
    uint32_t tiempo_ejecucion;
    time_t tiempo_entrada_block;
    int cpu_socket;
    // falta agregar cosas
} t_pcb;



typedef struct {
    int pid;
    int cpu_socket;
} t_quantum_args;

t_cpu* obtener_proxima_cpu_libre();

void obtener_config();
void verificar_conexion(int socket);
void aceptar_conexiones(int socket_servidor);


#endif


