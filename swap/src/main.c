#include "swap.h"
#include <fcntl.h>

t_config* config;
t_log* logger;
t_log_level log_level;

// Requerida por utils.c pero no usada directamente por SWAP
sem_t sem_cpus_libres;

char* ip_kernelmem;
char* puerto_kernelmem;
int socket_kmem;
char* swap_file_path;
int swap_file_size;
int block_size;
int fd_swap;

int main(int argc, char* argv[]) {
    saludar("swap");

    if (argc < 2) {
        printf("Uso: %s [Archivo Config]\n", argv[0]);
        return EXIT_FAILURE;
    }

    obtener_config(argv[1]);

    logger = log_create("swap.log","SWAP", true, log_level);

    inicializar_archivo_swap();

    socket_kmem = crear_conexion(ip_kernelmem, puerto_kernelmem);
    if(socket_kmem == -1){
    log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s", ip_kernelmem, puerto_kernelmem);
    return EXIT_FAILURE;
    }

    // Enviar tipo de modulo y esperar confirmacion del kernel memory
    t_modulo mi_tipo = SWAP;
    if (send(socket_kmem, &mi_tipo, sizeof(int), 0) == -1) {
        log_error(logger, "Error al enviar identificacion al kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    // KM lee block_size y total_size en el hilo principal antes de confirmar
    send(socket_kmem, &block_size, sizeof(int), 0);
    send(socket_kmem, &swap_file_size, sizeof(int), 0);

    int confirmacion = 0;
    if (recv(socket_kmem, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
        log_info(logger, "## Conectado a Kernel Memory");
    } else {
        log_error(logger, "Error en handshake con kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    int cod_op;
    while ((cod_op = recibir_operacion(socket_kmem)) != -1) {
        switch (cod_op) {

            case ESCRIBIR_BLOQUE_SWAP: {
                int pid;
                recv(socket_kmem, &pid, sizeof(int), MSG_WAITALL);
                uint32_t numero_bloque;
                recv(socket_kmem, &numero_bloque, sizeof(uint32_t), MSG_WAITALL);

                void* contenido = malloc(block_size);
                recv(socket_kmem, contenido, block_size, MSG_WAITALL);

                off_t posicion = (off_t)numero_bloque * block_size;
                pwrite(fd_swap, contenido, block_size, posicion);
                free(contenido);

                int ok = 1;
                send(socket_kmem, &ok, sizeof(int), 0);

                log_info(logger, "## PID: %d - Escritura del bloque: %u", pid, numero_bloque);
                break;
            }

            case LEER_BLOQUE_SWAP: {
                int pid;
                recv(socket_kmem, &pid, sizeof(int), MSG_WAITALL);
                uint32_t numero_bloque;
                recv(socket_kmem, &numero_bloque, sizeof(uint32_t), MSG_WAITALL);

                void* contenido = malloc(block_size);
                off_t posicion = (off_t)numero_bloque * block_size;
                pread(fd_swap, contenido, block_size, posicion);

                send(socket_kmem, contenido, block_size, 0);
                free(contenido);

                log_info(logger, "## PID: %d - Lectura del bloque: %u", pid, numero_bloque);
                break;
            }

            default:
                log_warning(logger, "Operacion recibida: %d (no implementada)", cod_op);
                break;
        }
    }

    log_error(logger, "Conexion con kernel memory perdida");
    close(socket_kmem);
    return EXIT_FAILURE;
}


void inicializar_archivo_swap(){
    fd_swap = open(swap_file_path, O_RDWR | O_CREAT, 0664);
    if (fd_swap == -1) {
        log_error(logger, "No se pudo abrir/crear el archivo de SWAP en %s", swap_file_path);
        exit(EXIT_FAILURE);
    }

    if (ftruncate(fd_swap, swap_file_size) == -1) {
        log_error(logger, "No se pudo fijar el tamaño del archivo de SWAP a %d bytes", swap_file_size);
        close(fd_swap);
        exit(EXIT_FAILURE);
    }

    log_info(logger, "Archivo de SWAP listo en %s (%d bytes, bloques de %d bytes)",
             swap_file_path, swap_file_size, block_size);
}

void obtener_config(char* config_path){
    config = config_create(config_path);
    ip_kernelmem = config_get_string_value(config, "IP_KMEM");
    puerto_kernelmem = config_get_string_value(config, "PUERTO_KMEM");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));

    swap_file_path = config_get_string_value(config, "SWAP_FILE_PATH");
    swap_file_size = config_get_int_value(config, "SWAP_FILE_SIZE");
    block_size = config_get_int_value(config, "BLOCK_SIZE");
}
