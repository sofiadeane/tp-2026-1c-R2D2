#include "io.h"

t_config* config;
t_log* logger;
t_log_level log_level;

// Requerida por utils.c pero no usada directamente por IO
sem_t sem_cpus_libres;

char* ip_kernel;
char* puerto_kernel;
int socket_ksch;
int peticion = 0;
char* tipo_io; 


void atender_stdin(int longitud) { 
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
    tipo_io = argv[2]; 

    saludar("io");
    obtener_config(argv[1]); 
    logger = log_create("io.log", "IO", true, log_level); 


    socket_ksch = crear_conexion(ip_kernel, puerto_kernel);
    if (socket_ksch == -1) {
        log_error(logger, "No se pudo conectar al kernel scheduler");
        return EXIT_FAILURE;
    }

    log_info(logger, "## Conectado a Kernel Scheduler"); 

    // enviar tipo de modulo y esperar confirmacion del scheduler
    t_modulo mi_tipo = IO;
    if (send(socket_ksch, &mi_tipo, sizeof(int), 0) == -1) {
        log_error(logger, "Error al enviar identificacion al scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    int largo_nombre = strlen(tipo_io) + 1;
    send(socket_ksch, &largo_nombre, sizeof(int), 0);
    send(socket_ksch, tipo_io, largo_nombre, 0);

    int confirmacion = 0;
    if (recv(socket_ksch, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
        log_info(logger, "Handshake exitoso con kernel scheduler");
    } else {
        log_error(logger, "Error en handshake con kernel scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    while (1) { // loop infinito
        // esperar petición del Kernel Scheduler
        int pid;
        if (recv(socket_ksch, &pid, sizeof(int), MSG_WAITALL) <= 0) {
            log_error(logger, "Conexion con Kernel Scheduler perdida");
            break;
        }

        peticion = pid;

        // El scheduler manda el tipo de operación antes de los parámetros.
        // Esto permite que un módulo con nombre compuesto (ej: "STDIN_STDOUT")
        // maneje tanto STDIN como STDOUT sin necesitar saber de antemano qué
        // le va a llegar. El protocolo es: pid | op_len | operacion | params...
        int op_len;
        recv(socket_ksch, &op_len, sizeof(int), MSG_WAITALL);
        char operacion[32] = {0};
        recv(socket_ksch, operacion, op_len, MSG_WAITALL);

        log_info(logger, "## PID: %d - Inicio de IO (%s)", peticion, operacion);

        // Despachar según la operación recibida, no según tipo_io del argv.
        // Así el mismo proceso puede ser reutilizado para múltiples tipos de IO.
        if (strcmp(operacion, "STDIN") == 0) {
            // KS manda cuántos bytes leer del dispositivo de entrada
            int longitud;
            recv(socket_ksch, &longitud, sizeof(int), MSG_WAITALL);
            atender_stdin(longitud);

        } else if (strcmp(operacion, "STDOUT") == 0) {
            // KS manda el tamaño y opcionalmente los bytes a imprimir.
            // Si tamanio == 0 significa que KS todavía no tiene los datos
            // (pendiente: leer de KM antes de enviar), se ignora sin crashear.
            int tamanio;
            recv(socket_ksch, &tamanio, sizeof(int), MSG_WAITALL);
            if (tamanio > 0) {
                char* mensaje = malloc(tamanio + 1);
                recv(socket_ksch, mensaje, tamanio, MSG_WAITALL);
                mensaje[tamanio] = '\0';
                atender_stdout(mensaje, tamanio);
                free(mensaje);
            }

        } else if (strcmp(operacion, "SLEEP") == 0) {
            // KS manda los milisegundos a dormir
            int tiempo_ms;
            recv(socket_ksch, &tiempo_ms, sizeof(int), MSG_WAITALL);
            atender_sleep(tiempo_ms);
        }

        log_info(logger, "## PID: %d - Fin de IO", peticion);

        // Confirmar al Kernel que la operación terminó.
        // El scheduler usa este ok para desbloquear el proceso y mandarlo a READY.
        int ok = 1;
        send(socket_ksch, &ok, sizeof(int), 0);

        peticion = 0;
    }

    return EXIT_SUCCESS; 
}

void obtener_config(char* path_config) { 
    config = config_create(path_config); 
    ip_kernel = config_get_string_value(config, "IP_KERNEL");
    puerto_kernel = config_get_string_value(config, "PUERTO_KERNEL");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}