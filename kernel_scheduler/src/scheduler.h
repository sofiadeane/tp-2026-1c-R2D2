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
// Representa un pedido de IO de un proceso
typedef struct {
    t_pcb* pcb;         // el proceso que quiere hacer IO
    char tipo[16];      // "SLEEP", "STDIN" o "STDOUT"
    int param_int;      // milisegundos (SLEEP), longitud (STDIN), o tamaño (STDOUT)
    char* param_str;    // el mensaje a imprimir (solo para STDOUT, sino es NULL)
} t_io_pedido;

// Representa un módulo IO conectado
typedef struct {
    char nombre[64];          // nombre del módulo, ej: "TECLADO"
    int socket;               // cómo hablarle
    t_queue* cola;            // procesos esperando que este módulo se libere
    pthread_mutex_t mutex;    // protege el acceso a la cola
    t_pcb* pcb_actual;        // proceso que está siendo atendido ahora (NULL si está libre)
    sem_t semaforo;           // señala que hay trabajo pendiente para este módulo
} t_io_modulo;

void obtener_config();
void verificar_conexion(int socket);
void aceptar_conexiones(int socket_servidor);

t_io_modulo* buscar_modulo_io(char* nombre);
void registrar_modulo_io(int socket, char* nombre);
void bloqueado_por_irse_a_io(t_pcb* pcb, char* nombre_io, t_io_pedido* pedido);


#endif


