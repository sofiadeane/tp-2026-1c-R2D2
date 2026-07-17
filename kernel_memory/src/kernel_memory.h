#ifndef KERNEL_MEMORY_H_
#define KERNEL_MEMORY_H_

#include <utils/hello.h>
#include <utils/utils.h>
#include <pthread.h>
#include <commons/string.h>
#include <errno.h>

// Proceso gestionado por el Kernel Memory
// Segmento suspendido en SWAP: no viaja a la CPU, es uso exclusivo de Kernel Memory.
typedef struct {
    int id_segmento;
    uint32_t tamanio;
    t_list* bloques_swap; // numeros de bloque, en orden
} t_segmento_suspendido;


typedef struct {
    uint32_t PC;
    uint8_t AX;
    uint8_t BX;
    uint8_t CX;
    uint8_t DX;
    uint32_t EAX;
    uint32_t EBX;
    uint32_t ECX;
    uint32_t EDX;
    uint32_t SI;
    uint32_t DI;
} __attribute__((packed)) t_registros;
typedef struct {
    int pid;
    char* path;
    t_registros_cpu contexto;
    t_list* segmentos;             // segmentos activos en memoria principal (viajan a la CPU)
    t_list* segmentos_suspendidos; // segmentos movidos a SWAP (t_segmento_suspendido*)
    t_registros registros;
} t_proceso_km;

// Un Memory Stick conectado, representado como una franja del espacio de memoria global.
// Ejemplo: si MS0 tiene 1024 bytes y MS1 tiene 512 bytes,
//   MS0 → dir_inicio=0,    tamanio=1024  (ocupa 0..1023)
//   MS1 → dir_inicio=1024, tamanio=512   (ocupa 1024..1535)
typedef struct {
    int socket;         // socket para enviarle ops de lectura/escritura
    uint32_t tamanio;   // bytes que puede almacenar
    uint32_t dir_inicio;// primera dirección física global que le corresponde
    pthread_mutex_t mutex; // serializa el acceso al socket (evita mensajes entrelazados)
    char ip[64];        // IP de escucha del MS (para informarle a las CPUs)
    char puerto[16];    // puerto de escucha del MS
} t_memory_stick_info;

typedef struct {
    uint32_t base;
    uint32_t limite;
} t_hueco;

// Variables globales
extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;
extern t_list* lista_procesos;
extern t_list* lista_huecos;
extern char* allocation_strategy;
extern t_list* cpus_conectadas;
extern sem_t sem_cpus_libres;
extern t_list* memory_sticks;        // lista de t_memory_stick_info* ordenada por dir_inicio
extern uint32_t memoria_total;       // suma de los tamaños de todos los MS conectados
extern pthread_mutex_t mutex_ms;     // protege memory_sticks y memoria_total
extern int socket_scheduler;         // socket hacia el Kernel Scheduler (para notificaciones)
extern int socket_swap;              // socket hacia el modulo SWAP
extern int block_size_swap;          // tamano de cada bloque de SWAP
extern int swap_total_size;          // tamano total del archivo de SWAP
extern int segment_max_size;         // tamano maximo de cualquier segmento (SEGMENT_MAX_SIZE)
extern t_list* lista_bloques_swap_libres;
extern bool bloques_swap_inicializados;

// Configuración
void obtener_config();

// Loop que acepta conexiones de CPU, Kernel Scheduler y Memory Sticks
void aceptar_clientes_km(int socket_servidor);
void atender_cliente(int socket_cliente, char* tipo_cliente);

// Gestión de segmentos y procesos
t_hueco* encontrar_hueco(uint32_t tamano);
int crear_proceso(int pid, char* path);
int crear_segmento(int pid, int id_seg, uint32_t tamano);
void registrar_segmento_pendiente(int pid, int id_seg, uint32_t tamano);
void eliminar_segmento(int pid, int id_seg);
void finalizar_proceso(int pid);
char* obtener_instruccion(int pid, uint32_t pc);

// Gestión de bloques de SWAP
void inicializar_bloques_swap();
int obtener_bloque_libre();
void liberar_bloque_swap(int numero_bloque);
void suspender_proceso(int pid);
int desuspender_proceso(int pid);

// Gestión de Memory Sticks
t_memory_stick_info* encontrar_memory_stick(uint32_t dir_fisica, uint32_t* dir_local);
void* leer_de_memoria(uint32_t dir_fisica, uint32_t tamanio);
void escribir_en_memoria(uint32_t dir_fisica, void* bytes, uint32_t tamanio);

// Traduccion de direccion logica de un PID a direccion fisica (para STDIN/STDOUT)
bool traducir_direccion(int pid, uint32_t dir_logica, uint32_t tamanio, uint32_t* dir_fisica);

#endif
