#include "io.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* ip_kernel;
char* puerto_kernel;
int socket_ksch;
int peticion = 0;


int longitud = 0;
string mensaje = "";

void atender_stdin(int pid, string mensaje) {
    char* buffer = malloc(longitud + 1);
        memset(buffer, '\0', longitud + 1);

        log_info(logger, "## PID: %d - Ingrese %d caracteres:", peticion, longitud);

        char input[4096];
        if (fgets(input, sizeof(input), stdin) != NULL) {
            int len = strlen(input);
            if (len > 0 && input[len - 1] == '\n') {
                input[len - 1] = '\0';
                len--;
            }
            int a_copiar = len < longitud ? len : longitud;
            memcpy(buffer, input, a_copiar);
        }

        send(socket_ksch, buffer, longitud, 0);
        free(buffer);
};

void atender_stdout(char* mensajeSalida, int tamanio) {
    log_info(logger, "## PID: %d - %s", peticion, mensajeSalida);
    printf("%s\n", mensajeSalida);
}


void atender_sleep(int tiempo_ms) {
    log_info(logger, "## PID: %d - Haciendo sleep por %d milisegundos.", peticion, tiempo_ms);
    usleep(tiempo_ms * 1000);
}



int main(int argc, char* argv[]) {
<<<<<<< HEAD
=======
    saludar("io");
    obtener_config();
>>>>>>> 2a1287b35b278b742eb29a066810e9d5214ce6ef

    logger = log_create("io.log", "IO", true, log_level);
    saludar("io");
    obtener_config();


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

<<<<<<< HEAD
    while (1) { // Es para que no salga del loop, IO tiene que escuchar siempre
        // Esperar petición del Kernel Scheduler (bloquea hasta que llegue algo)
        int pid;
        if (recv(socket_ksch, &pid, sizeof(int), MSG_WAITALL) <= 0) {
            log_error(logger, "Conexion con Kernel Scheduler perdida");
            break;
        }

        peticion = pid;
        log_info(logger, "## PID: %d - Inicio de IO", peticion);

        // Recibir parámetros y atender según tipo
        if (strcmp(tipo_io, "STDIN") == 0) {
            int longitud;
            recv(socket_ksch, &longitud, sizeof(int), MSG_WAITALL);
            atender_stdin(longitud);

        } else if (strcmp(tipo_io, "STDOUT") == 0) {
            int tamanio;
            recv(socket_ksch, &tamanio, sizeof(int), MSG_WAITALL);
            char* mensaje = malloc(tamanio + 1);
            recv(socket_ksch, mensaje, tamanio, MSG_WAITALL);
            mensaje[tamanio] = '\0';
            atender_stdout(mensaje, tamanio);
            free(mensaje);

        } else if (strcmp(tipo_io, "SLEEP") == 0) {
            int tiempo_ms;
            recv(socket_ksch, &tiempo_ms, sizeof(int), MSG_WAITALL);
            atender_sleep(tiempo_ms);
        }

        log_info(logger, "## PID: %d - Fin de IO", peticion);

        // Confirmar al Kernel que terminó
        int ok = 1;
        send(socket_ksch, &ok, sizeof(int), 0);

        peticion = 0;
    }
=======
    

    return 0;
}
>>>>>>> 2a1287b35b278b742eb29a066810e9d5214ce6ef

void obtener_config() {
    config = config_create("io.config");
    ip_kernel = config_get_string_value(config, "IP_KERNEL");
    puerto_kernel = config_get_string_value(config, "PUERTO_KERNEL");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}