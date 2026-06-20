#ifndef KERNEL_MEMORY_H_
#define KERNEL_MEMORY_H_

#include <utils/hello.h>
#include <utils/utils.h>
#include <pthread.h>

// Proceso gestionado por el Kernel Memory
typedef struct {
    int pid;
    char* path;
    t_registros_cpu contexto;
    // t_list* segmentos;  // TODO Issue 3: tabla de segmentos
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
} t_memory_stick_info;

// Variables globales
extern t_config* config;
extern t_log* logger;
extern t_log_level log_level;
extern char* puerto_escucha;
extern t_list* procesos;     // Issue 3: lista de procesos gestionados
extern pthread_mutex_t mutex_procesos;

extern t_list* memory_sticks;        // lista de t_memory_stick_info* ordenada por dir_inicio
extern uint32_t memoria_total;       // suma de los tamaños de todos los MS conectados
extern pthread_mutex_t mutex_ms;     // protege memory_sticks y memoria_total

extern int socket_scheduler;         // socket hacia el Kernel Scheduler (para notificaciones)

// Configuración
void obtener_config();

// Loop que acepta conexiones de CPU, Kernel Scheduler y Memory Sticks
void aceptar_clientes_km(int socket_servidor);

// Gestión de Memory Sticks
t_memory_stick_info* encontrar_memory_stick(uint32_t dir_fisica, uint32_t* dir_local);
void* leer_de_memoria(uint32_t dir_fisica, uint32_t tamanio);
void escribir_en_memoria(uint32_t dir_fisica, void* bytes, uint32_t tamanio);

#endif
