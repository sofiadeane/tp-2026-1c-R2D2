#include <scheduler.h>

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
        exit(EXIT_FAILURE); 
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level=log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"IP_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
}


int main(){
    obtener_config();

    logger = log_create("kernel.log", "KERNEL",true,log_level);
    socket_servidor = iniciar_servidor(puerto_escucha);
    printf("Intentando conectar a IP: %s, Puerto: %s\n", ip_kernel_memory, puerto_kernel_memory);
    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    
    verificar_conexion(socket_kernel_memory);

    log_info(logger, "llegue hasta aca");
    socket_io = esperar_conexion(socket_servidor);
    log_info(logger, "Se conecto un i/o");

    //  identificar un IO y decirle q esta todo chill
    t_modulo tipo_cliente;
    recv(socket_io, &tipo_cliente, sizeof(int), 0);
    int confirmacion = 1;
    send(socket_io, &confirmacion, sizeof(int), 0);

    if (tipo_cliente == IO) {
        log_info(logger, "Se conecto un modulo IO");
    } else {
        log_info(logger, "Se conecto un cliente de tipo desconocido: %d", tipo_cliente);
    }

    // liberar_conexion();
    return 0;
}

