#ifndef KERNEL_H
#define KERNEL_H

#include <utils/hello.h>
#include <utils/utils.h>

#define DESALOJO_POR_PRIORIDAD    1
#define DESALOJO_POR_QUANTUM      2
#define DESALOJO_POR_COMPACTACION 3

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
    int quantum_restante;
    int cola_original;
    int motivo_desalojo;
    int generacion_bloqueo; // se incrementa cada vez que el proceso entra a BLOCK; permite
                             // detectar si un hilo_monitor_suspension viejo (de un bloqueo
                             // anterior ya resuelto) esta actuando sobre un bloqueo distinto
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
    uint32_t dir_logica; // direccion logica del pedido (STDIN/STDOUT), para hablar con Kernel Memory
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

// Representa un mutex del sistema
typedef struct {
    char nombre[64];
    bool libre;                    
    uint32_t pid_owner;            
    t_queue* cola_bloqueados;      
    pthread_mutex_t mutex_interno; 
    int prioridad_original_owner;
} t_mutex_simulado;

extern t_list* lista_mutexes;
extern pthread_mutex_t mutex_lista_mutexes;
extern t_list* lista_todos_pcb;
extern pthread_mutex_t mutex_lista_todos_pcb;

// --- Variables para Mediano Plazo ---
extern int suspension_timeout;
extern t_queue* cola_susp_ready;
extern t_queue* cola_susp_block;
extern pthread_mutex_t mutex_susp_ready;
extern pthread_mutex_t mutex_susp_block;

void obtener_config(char* config_path);
void verificar_conexion(int socket);
void aceptar_conexiones(int socket_servidor);

t_io_modulo* buscar_modulo_io(char* nombre);
void registrar_modulo_io(int socket, char* nombre);
void bloqueado_por_irse_a_io(t_pcb* pcb, char* nombre_io, t_io_pedido* pedido);

// Funciones de mutex
t_mutex_simulado* buscar_mutex(const char* nombre);
void crear_mutex_si_no_existe(const char* nombre);
t_pcb* buscar_pcb_por_pid(uint32_t pid);
void manejar_mutex_lock(int socket_cpu, uint32_t pid, char* nombre_mutex);
void manejar_mutex_unlock(int socket_cpu, uint32_t pid, char* nombre_mutex);
void manejar_op_cpu(int socket, int op_code); 
void escuchar_conexiones();   

extern t_queue** colas_ready;
extern int num_colas;
extern char** queues_algorithms;
extern pthread_mutex_t* mutexes_ready;
extern sem_t* sem_procesos_en_ready;
extern sem_t sem_procesos_en_ready_global;
extern pthread_mutex_t mutex_quantum;

void agregar_a_ready(t_pcb* pcb);
t_pcb* seleccionar_proceso_cmn();
void mover_a_cola_correcta(t_pcb* pcb);
void reubicar_en_cola(t_pcb* pcb, int nueva_prioridad);
void heredar_prioridad(t_mutex_simulado* mutex, uint32_t pid_bloqueado);
void restaurar_prioridad(t_mutex_simulado* mutex);
t_pcb* obtener_proceso_en_exec();
void desalojar_por_prioridad(t_pcb* pcb_desalojado);
void inicializar_colas_ready();
void finalizar_proceso(t_pcb* pcb, char* motivo);

// --- Firmas de funciones para Mediano Plazo ---
void* hilo_monitor_suspension(void* arg);
void intentar_desuspender_procesos();

#endif