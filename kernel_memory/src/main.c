#include <utils/hello.h>

// int main(int argc, char* argv[]) {
//     saludar("kernel_memory");
//     return 0;
// }

#include "kernel_memory.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* puerto_escucha;
extern char* scripts_basepath;
extern int instruction_delay;
extern t_list* procesos;
extern pthread_mutex_t mutex_procesos;

int main(int argc, char* argv[]) {
    saludar("kernel_memory");
    obtener_config();
    
    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
    }

    if (procesos == NULL) procesos = list_create();
    pthread_mutex_init(&mutex_procesos, NULL);

    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return 1;
    }
    
    cpus_conectadas = list_create();
    sem_init(&sem_cpus_libres, 0, 0);

    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
    aceptar_conexiones(socket_servidor);
    
    return 0;
}

void obtener_config() {
    config = config_create("src/kernel_memory.config");
    if (!config) {
        printf("Error al cargar la configuración\n");
        exit(1);
    }
    puerto_escucha = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
    scripts_basepath = config_get_string_value(config, "SCRIPTS_BASEPATH");
    instruction_delay = config_get_int_value(config, "INSTRUCTION_DELAY");
}