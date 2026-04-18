#include "io.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* ip_kernel;
char* puerto_kernel;
int socket_ksch;

int main(int argc, char* argv[]) {
    saludar("io");
    obtener_config();

    logger = log_create("io.log", "IO", true, log_level);

    socket_ksch = crear_conexion(ip_kernel, puerto_kernel);
    if (socket_ksch == -1) {
        log_error(logger, "No se pudo conectar al kernel scheduler");
        return EXIT_FAILURE;
    }

    log_info(logger, "Conectado al kernel scheduler");

    // Enviar tipo de modulo y esperar confirmacion del scheduler
    t_modulo mi_tipo = IO;
    if (send(socket_ksch, &mi_tipo, sizeof(int), 0) == -1) {
        log_error(logger, "Error al enviar identificacion al scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    int confirmacion = 0;
    if (recv(socket_ksch, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
        log_info(logger, "Handshake exitoso con kernel scheduler");
    } else {
        log_error(logger, "Error en handshake con kernel scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    

    return 0;
}

void obtener_config() {
    config = config_create("io.config");
    ip_kernel = config_get_string_value(config, "IP_KERNEL");
    puerto_kernel = config_get_string_value(config, "PUERTO_KERNEL");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}