#include <stdlib.h>
#include <stdint.h>
#include <sys/socket.h>
#include <commons/log.h>
#include <netdb.h>
#include <unistd.h>
#include <commons/config.h>
#include <commons/collections/list.h>
#include <string.h>
#include <assert.h>
#include <pthread.h>
#include <commons/collections/queue.h>
#include <semaphore.h>

extern t_log* logger;
extern t_list* cpus_conectadas;
extern sem_t sem_cpus_libres;
extern pthread_mutex_t mutex_cpus;


// Estructuras para manejo de paquetes
/*
typedef enum {
    MENSAJE,
    PAQUETE
} op_code;
*/
typedef enum {
    MENSAJE,
    PAQUETE,
    INICIAR_PROCESO,
    PROCESO_INICIADO,
    CORRUPCION_MEMORIA,
    NUEVA_MEMORIA_DISPONIBLE,
    PEDIR_INSTRUCCIONES,
    CONSULTAR_ESPACIO_LIBRE,
    LEER_MEMORIA,

    ESCRIBIR_MEMORIA,
    EJECUTAR_PROCESO,
    INTERRUPCION,
    SYSCALL,
    SYSCALL_OK,
    FIN_PROCESO,
    PEDIR_CONTEXTO,
    GUARDAR_CONTEXTO,
    MUTEX_LOCK,
    MUTEX_UNLOCK,
    SEG_FAULT,
    ESCRIBIR_BLOQUE_SWAP,
    LEER_BLOQUE_SWAP,
    SUSPENDER_PROCESO,
    PROCESO_SUSPENDIDO,
    DESSUSPENDER_PROCESO,
    PROCESO_DESSUSPENDIDO,
    CREAR_SEGMENTO,
    SEGMENTO_CREADO,
    ELIMINAR_SEGMENTO,
    SEGMENTO_ELIMINADO,
    INICIAR_COMPACTACION,
    CPUS_DESALOJADAS,
    FIN_COMPACTACION,
    DESSUSPENSION_FALLIDA
} op_code;

#define MAX_SEGMENTOS 256

typedef struct {
    int      id_segmento;
    uint32_t base;
    uint32_t limite;
} t_segmento;

typedef struct {
    int size;
    void* stream;
} t_buffer;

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
    op_code codigo_operacion;
    t_estado estado;
    t_buffer* buffer;
} t_paquete;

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

typedef struct {
    int id;
    int socket;
    int socket_interrupt;
    bool libre;
    int cpu_socket;
} t_cpu;


int iniciar_servidor(char* puerto);
int esperar_conexion(int socket_servidor);
t_cpu* registrar_cpu(int socket, int cpu_id);
int crear_conexion(char *ip, char* puerto);
void liberar_conexion(int socket_cliente);
//t_log* iniciar_logger(void);

// Funciones para el manejo de paquetes
void* serializar_paquete(t_paquete* paquete, int bytes);
void enviar_mensaje(char* mensaje, int socket_cliente);
void crear_buffer(t_paquete* paquete);
t_paquete* crear_paquete(void);
void agregar_a_paquete(t_paquete* paquete, void* valor, int tamanio);
void enviar_paquete(t_paquete* paquete, int socket_cliente);
void eliminar_paquete(t_paquete* paquete);
int recibir_operacion(int socket_cliente);
void* recibir_buffer(int* size, int socket_cliente);
void recibir_mensaje(int socket_cliente);
t_list* recibir_paquete(int socket_cliente);
void* manejar_cliente(void*args);
void aceptar_conexiones(int socket_servidor);
void atender_cliente(int socket_cliente, char* tipo_cliente);

uint32_t minimo_entre(uint32_t a, uint32_t b);