#include <scheduler.h>

/*
int main(int argc, char* argv[]) {
    saludar("kernel_scheduler");
    return 0;
}
*/


int socket_servidor;
char* puerto_escucha;
t_config* config;
int socket_io;
t_log* logger;
t_log_level log_level;
char* ip_kernel_memory;
char* puerto_kernel_memory;
int socket_kernel_memory;

void obtener_config(){
    config = config_create("src/scheduler.config");

    if (config == NULL) {
        printf("ERROR: No se pudo encontrar o leer el archivo de configuracion.\n");
        exit(EXIT_FAILURE); // Corta la ejecución de forma limpia
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level=log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
}


int main(){
//    saludar("kernel");
    obtener_config();

    logger = log_create("kernel.log", "KERNEL",true,log_level);
    socket_servidor = iniciar_servidor(puerto_escucha);
    log_info(logger, "se inicio el servidor");
    socket_io = esperar_conexion(socket_servidor);
    log_info(logger, "Se conecto un i/o");

    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    log_info(logger, "llegue hasta aca");
    // liberar_conexion();
    return 0;
}


