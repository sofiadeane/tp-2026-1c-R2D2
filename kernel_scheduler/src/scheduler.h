#ifndef KERNEL_H
#define KERNEL_H

#include <utils/hello.h>
#include <utils/utils.h>

// ---------------- Estructuras ----------------

typedef enum {
    DESALOJO_POR_QUANTUM, // el caso normal: nadie marco otro motivo
    DESALOJO_POR_PRIORIDAD,
    DESALOJO_POR_COMPACTACION
} t_motivo_desalojo;

typedef struct t_mutex_simulado t_mutex_simulado;

typedef struct {
    uint32_t pid;
    t_estado estado;
    int prioridad;           // la que se usa para planificar (puede ser heredada)
    int prioridad_base;      // la que pidio INIT_PROC
    t_motivo_desalojo motivo_desalojo;
    int generacion_bloqueo;  // se incrementa cada vez que el proceso entra a BLOCK; permite
                             // detectar si un hilo_monitor_suspension viejo (de un bloqueo
                             // anterior ya resuelto) esta actuando sobre un bloqueo distinto
    bool suspension_en_curso; // Kernel Memory todavia lo esta moviendo a SWAP
    bool existe_en_memoria;   // Kernel Memory acepto crearlo
    t_mutex_simulado* mutex_esperado; // el que lo tiene bloqueado (NULL si no espera ninguno)
} t_pcb;

typedef struct {
    int id;
    int socket;
    int socket_interrupt;    // -1 hasta que la CPU conecta el canal de interrupciones
    bool libre;              // puede recibir un proceso
    bool ejecutando;         // esta corriendo instrucciones (false mientras se atiende su syscall)
    t_pcb* pcb;              // proceso que tiene asignado (NULL si no tiene)
    int nro_ejecucion;       // identifica el turno actual, para no interrumpir a otro proceso
} t_cpu;

// Representa un pedido de IO de un proceso
typedef struct {
    t_pcb* pcb;         // el proceso que quiere hacer IO
    char* tipo;         // "SLEEP", "STDIN" o "STDOUT"
    int param_int;      // milisegundos (SLEEP), longitud (STDIN), o tamaño (STDOUT)
    void* bytes;        // lo que hay que imprimir (solo para STDOUT, sino es NULL)
    uint32_t dir_logica; // donde escribir lo leido (solo para STDIN)
} t_io_pedido;

// Representa un módulo IO conectado
typedef struct {
    char nombre[64];    // nombre del módulo, ej: "TECLADO"
    int socket;         // cómo hablarle
    bool conectado;
    t_list* cola;       // t_io_pedido* esperando que este módulo se libere
    bool ocupado;
} t_io_modulo;

// Representa un mutex del sistema
struct t_mutex_simulado {
    char* nombre;
    t_pcb* owner;       // NULL si esta libre
    t_list* bloqueados; // t_pcb* que lo esperan, en orden de llegada
};

#endif
