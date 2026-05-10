#include <scheduler.h>
#include <stdlib.h> // Para EXIT_FAILURE
#include <stdio.h>

// para levantar el modulo haces make y despues le pasas "./bin/kernel_scheduler ./src/scheduler.config /home/utnso/plug-n-pray-pruebas/proceso_cero.txt"

int socket_servidor;
char* puerto_escucha;
t_config* config;
int socket_io;
t_log* logger;
t_log_level log_level;
char* ip_kernel_memory;
char* puerto_kernel_memory;
int socket_kernel_memory;

char* path_proceso_inicial;

t_queue* cola_new;
t_queue* cola_ready;
pthread_mutex_t mutex_new;
pthread_mutex_t mutex_ready;
sem_t sem_procesos_en_new;
/*
void obtener_config(){
    config = config_create("src/scheduler.config");

    if (config == NULL) {
        printf("ERROR: No se pudo encontrar o leer el archivo de configuracion.\n");
        exit(EXIT_FAILURE); 
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level=log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"IP_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
}
*/
void obtener_config(char* config_path){
    config = config_create(config_path);

    if (config == NULL) {
        printf("ERROR: No se pudo encontrar o leer el archivo de configuracion en: %s\n", config_path);
        exit(EXIT_FAILURE); 
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"IP_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
}

void bsod() {
    log_error(logger, "BLUE SCREEN OF DEATH (BSOD): Corrupcion de memoria detectada. Finalizando sistema.");
    // Falta liberar memoria de colas y cerrar sockets
    exit(EXIT_FAILURE); 
}

void* hilo_escucha_memoria(void* arg) {
    int cod_op;
    while(1) {
        cod_op = recibir_operacion(socket_kernel_memory);
        
        switch (cod_op) {
            case CORRUPCION_MEMORIA:
                bsod();
                break;
            case -1:
                log_error(logger, "Se perdio la conexion con Kernel Memory.");
                exit(EXIT_FAILURE);
                break;
            default:
                log_warning(logger, "Operacion desconocida recibida desde Memoria: %d", cod_op);
                break;
        }
    }
    return NULL;
}

void* hilo_planificador_largo_plazo(void* arg) {
    while(1) {
        sem_wait(&sem_procesos_en_new);

        pthread_mutex_lock(&mutex_new);
        t_pcb* pcb = queue_pop(cola_new);
        pthread_mutex_unlock(&mutex_new);

        pcb->estado = READY;

        pthread_mutex_lock(&mutex_ready);
        queue_push(cola_ready, pcb);
        pthread_mutex_unlock(&mutex_ready);

        log_info(logger, "## (%d) Pasa del estado NEW al estado READY", pcb->pid);
    }
    return NULL;
}

void crear_proceso_inicial(char* path) {
    t_pcb* pcb_inicial = malloc(sizeof(t_pcb));
    pcb_inicial->pid = 0;
    pcb_inicial->estado = NEW;

    log_info(logger, "## (%d) Se crea el proceso - Estado: NEW", pcb_inicial->pid);

    pthread_mutex_lock(&mutex_new);
    queue_push(cola_new, pcb_inicial);
    pthread_mutex_unlock(&mutex_new);

    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = INICIAR_PROCESO;
    
    agregar_a_paquete(paquete, &(pcb_inicial->pid), sizeof(uint32_t));
    agregar_a_paquete(paquete, path, strlen(path) + 1);
    
    enviar_paquete(paquete, socket_kernel_memory);
    eliminar_paquete(paquete);

    sem_post(&sem_procesos_en_new); 
}


int main(int argc, char* argv[]){
    if (argc < 3) {
        printf("ERROR: Faltan parametros.\n");
        printf("Uso correcto: %s [Archivo Config] [Path Proceso Inicial]\n", argv[0]);
        return EXIT_FAILURE;
    }

    path_proceso_inicial = argv[2];
    obtener_config(argv[1]);

    logger = log_create("kernel.log", "KERNEL", true, log_level);
    log_info(logger, "Path del proceso inicial seteado en: %s", path_proceso_inicial);

    socket_servidor = iniciar_servidor(puerto_escucha);

    printf("Intentando conectar a IP: %s, Puerto: %s\n", ip_kernel_memory, puerto_kernel_memory);
    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    verificar_conexion(socket_kernel_memory);

    cola_new = queue_create();
    cola_ready = queue_create();
    pthread_mutex_init(&mutex_new, NULL);
    pthread_mutex_init(&mutex_ready, NULL);
    sem_init(&sem_procesos_en_new, 0, 0);

    pthread_t hilo_memoria;
    pthread_create(&hilo_memoria, NULL, hilo_escucha_memoria, NULL);
    pthread_detach(hilo_memoria);

    pthread_t hilo_largo_plazo;
    pthread_create(&hilo_largo_plazo, NULL, hilo_planificador_largo_plazo, NULL);
    pthread_detach(hilo_largo_plazo);

    crear_proceso_inicial(path_proceso_inicial);

    aceptar_conexiones(socket_servidor);

    return 0;
}


typedef struct {
    int socket;
    char* tipo;  // "CPU", "IO", "PROCESO", etc.
    int id;      // Para identificar CPUs o procesos
} t_cliente_scheduler;


