#include "swap.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* ip_kernelmem;
char* puerto_kernelmem;
int socket_kmem;

int main(int argc, char* argv[]) {
    saludar("swap");
    obtener_config();

    logger = log_create("swap.log","SWAP", true, log_level);


    socket_kmem = crear_conexion(ip_kernelmem, puerto_kernelmem);
    if(socket_kmem == -1){
    log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s", ip_kernelmem, puerto_kernelmem);
    return EXIT_FAILURE;
    }

    log_info(logger, "Conectado al kernel memory");

    // Enviar tipo de modulo y esperar confirmacion del kernel memory
    t_modulo mi_tipo = SWAP;
    if (send(socket_kmem, &mi_tipo, sizeof(int), 0) == -1) {
        log_error(logger, "Error al enviar identificacion al kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    int confirmacion = 0;
    if (recv(socket_kmem, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
        log_info(logger, "Handshake exitoso con kernel memory");
    } else {
        log_error(logger, "Error en handshake con kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    int cod_op;
    while ((cod_op = recibir_operacion(socket_kmem)) != -1) {
        log_warning(logger, "Operacion recibida: %d (no implementada)", cod_op);
    }

    log_error(logger, "Conexion con kernel memory perdida");
    close(socket_kmem);
    return EXIT_FAILURE;
}


void obtener_config(){
    config = config_create("swap.config");
    ip_kernelmem = config_get_string_value(config, "IP_KMEM");
    puerto_kernelmem = config_get_string_value(config, "PUERTO_KMEM");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}
