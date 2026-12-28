#include "io.h"

t_config* config;
t_log* logger;
t_log_level log_level;

char* ip_kernel;
char* puerto_kernel;
int socket_ksch;
int peticion = 0;
char* tipo_io; 


void atender_stdin(int longitud) { 
        char* buffer = calloc(longitud + 1, 1);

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

        enviar_todo(socket_ksch, buffer, longitud);
        free(buffer);
}

void atender_stdout(char* mensajeSalida) {
    log_info(logger, "## PID: %d - %s", peticion, mensajeSalida);
    printf("%s\n", mensajeSalida);
}


void atender_sleep(int tiempo_ms) {
    log_info(logger, "## PID: %d - Haciendo sleep por %d milisegundos.", peticion, tiempo_ms);
    usleep(tiempo_ms * 1000);
}



int main(int argc, char* argv[]) {
    if (argc < 3) {
        printf("Uso: %s [Archivo Config] [Nombre: SLEEP, STDIN, STDOUT]\n", argv[0]);
        return EXIT_FAILURE;
    }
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
    if (!enviar_todo(socket_ksch, &mi_tipo, sizeof(int))) {
        log_error(logger, "Error al enviar identificacion al scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    int largo_nombre = strlen(tipo_io) + 1;
    enviar_todo(socket_ksch, &largo_nombre, sizeof(int));
    enviar_todo(socket_ksch, tipo_io, largo_nombre);

    int confirmacion = 0;
    if (recibir_todo(socket_ksch, &confirmacion, sizeof(int)) && confirmacion == 1) {
        log_info(logger, "Handshake exitoso con kernel scheduler");
    } else {
        log_error(logger, "Error en handshake con kernel scheduler");
        close(socket_ksch);
        return EXIT_FAILURE;
    }

    while (1) { // loop infinito
        // esperar petición del Kernel Scheduler
        int pid;
        if (!recibir_todo(socket_ksch, &pid, sizeof(int))) {
            log_error(logger, "Conexion con Kernel Scheduler perdida");
            break;
        }

        peticion = pid;

        // El scheduler manda el tipo de operación antes de los parámetros.
        // Esto permite que un módulo con nombre compuesto (ej: "STDIN_STDOUT")
        // maneje tanto STDIN como STDOUT sin necesitar saber de antemano qué
        // le va a llegar. El protocolo es: pid | op_len | operacion | params...
        // Las tres operaciones llevan un unico entero: milisegundos o cantidad de bytes.
        char operacion[32];
        int parametro;
        if (!recibir_cadena(socket_ksch, operacion, sizeof(operacion)) ||
            !recibir_todo(socket_ksch, &parametro, sizeof(int)) ||
            parametro < 0 || (strcmp(operacion, "SLEEP") != 0 && parametro > MAX_BUFFER)) {
            log_error(logger, "Pedido invalido de Kernel Scheduler");
            break;
        }

        log_info(logger, "## PID: %d - Inicio de IO", peticion);

        // Despachar según la operación recibida, no según tipo_io del argv.
        // Así el mismo proceso puede ser reutilizado para múltiples tipos de IO.
        if (strcmp(operacion, "STDIN") == 0) {
            // KS manda cuántos bytes leer del dispositivo de entrada
            atender_stdin(parametro);

        } else if (strcmp(operacion, "STDOUT") == 0) {
            // KS manda el tamaño y los bytes a imprimir. Si el tamaño es 0 no hay
            // nada para imprimir.
            if (parametro > 0) {
                char* mensaje = calloc(parametro + 1, 1);
                if (!recibir_todo(socket_ksch, mensaje, parametro)) {
                    free(mensaje);
                    break;
                }
                atender_stdout(mensaje);
                free(mensaje);
            }

        } else if (strcmp(operacion, "SLEEP") == 0) {
            // KS manda los milisegundos a dormir
            atender_sleep(parametro);
        }

        log_info(logger, "## PID: %d - Fin de IO", peticion);

        // Confirmar al Kernel que la operación terminó.
        // El scheduler usa este ok para desbloquear el proceso y mandarlo a READY.
        int ok = 1;
        enviar_todo(socket_ksch, &ok, sizeof(int));

        peticion = 0;
    }

    return EXIT_SUCCESS; 
}

void obtener_config(char* path_config) { 
    config = config_create(path_config); 
    if (config == NULL) {
        printf("ERROR: No se pudo leer el archivo de configuracion en: %s\n", path_config);
        exit(EXIT_FAILURE);
    }
    ip_kernel = config_get_string_value(config, "IP_KERNEL");
    puerto_kernel = config_get_string_value(config, "PUERTO_KERNEL");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}
