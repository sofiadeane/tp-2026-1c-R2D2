#include <stdlib.h>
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
    INICIAR_PROCESO, // Para pedirle a memoria que inicialice estructuras
    CORRUPCION_MEMORIA, // Para recibir el aviso de BSOD
    PEDIR_INSTRUCCIONES,
    CONSULTAR_ESPACIO_LIBRE,
    LEER_MEMORIA,

    ESCRIBIR_MEMORIA,
    EJECUTAR_PROCESO,
    INTERRUPCION,
    SYSCALL,
    FIN_PROCESO,
    PEDIR_CONTEXTO,
    GUARDAR_CONTEXTO
} op_code;

typedef struct {
    int size;
    void* stream;
} t_buffer;

typedef struct {
    op_code codigo_operacion;
    t_buffer* buffer;
} t_paquete;

typedef struct {
    int id;
    int socket;
    bool libre;
    int cpu_socket;
} t_cpu;


int iniciar_servidor(char* puerto);
int esperar_conexion(int socket_servidor);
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