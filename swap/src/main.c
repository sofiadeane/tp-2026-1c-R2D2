#include "swap.h"
#include <fcntl.h>

t_config* config;
t_log* logger;
t_log_level log_level;

char* ip_kernelmem;
char* puerto_kernelmem;
int socket_kmem;
char* swap_file_path;
int swap_file_size;
int block_size;
int fd_swap;

// Lee o escribe un bloque completo. Devuelve false si hay que cortar la conexion:
// contestar "ok" sin haber guardado el bloque seria perder la memoria de un proceso.
static bool atender_bloque(int cod_op) {
    int pid;
    uint32_t numero_bloque;
    if (!recibir_todo(socket_kmem, &pid, sizeof(int)) ||
        !recibir_todo(socket_kmem, &numero_bloque, sizeof(uint32_t))) return false;

    if (numero_bloque >= (uint32_t) (swap_file_size / block_size)) {
        log_error(logger, "## PID: %d - El bloque %u no existe", pid, numero_bloque);
        return false;
    }

    off_t posicion = (off_t) numero_bloque * block_size;
    char* contenido = calloc(block_size, 1);
    bool salio_bien;

    if (cod_op == ESCRIBIR_BLOQUE_SWAP) {
        int ok = 1;
        salio_bien = recibir_todo(socket_kmem, contenido, block_size) &&
                     pwrite(fd_swap, contenido, block_size, posicion) == block_size &&
                     enviar_todo(socket_kmem, &ok, sizeof(int));
    } else {
        salio_bien = pread(fd_swap, contenido, block_size, posicion) == block_size &&
                     enviar_todo(socket_kmem, contenido, block_size);
    }
    free(contenido);

    if (salio_bien) {
        log_info(logger, "## PID: %d - %s del bloque: %u", pid,
                 cod_op == ESCRIBIR_BLOQUE_SWAP ? "Escritura" : "Lectura", numero_bloque);
    } else {
        log_error(logger, "## PID: %d - Fallo el acceso al bloque %u", pid, numero_bloque);
    }
    return salio_bien;
}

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
    if (socket_kmem == -1) {
        log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s", ip_kernelmem, puerto_kernelmem);
        return EXIT_FAILURE;
    }

    // Enviar tipo de modulo y esperar confirmacion del kernel memory
    t_modulo mi_tipo = SWAP;
    if (!enviar_todo(socket_kmem, &mi_tipo, sizeof(int))) {
        log_error(logger, "Error al enviar identificacion al kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    // KM lee block_size y total_size en el hilo principal antes de confirmar
    enviar_todo(socket_kmem, &block_size, sizeof(int));
    enviar_todo(socket_kmem, &swap_file_size, sizeof(int));

    int confirmacion = 0;
    if (recibir_todo(socket_kmem, &confirmacion, sizeof(int)) && confirmacion == 1) {
        log_info(logger, "## Conectado a Kernel Memory");
    } else {
        log_error(logger, "Error en handshake con kernel memory");
        close(socket_kmem);
        return EXIT_FAILURE;
    }

    int cod_op;
    while ((cod_op = recibir_operacion(socket_kmem)) != -1) {
        if (cod_op != ESCRIBIR_BLOQUE_SWAP && cod_op != LEER_BLOQUE_SWAP) {
            log_warning(logger, "Operacion recibida: %d (no implementada)", cod_op);
            continue;
        }
        if (!atender_bloque(cod_op)) break;
    }

    log_error(logger, "Conexion con kernel memory perdida");
    close(socket_kmem);
    return EXIT_FAILURE;
}


void inicializar_archivo_swap(){
    // El archivo guarda la memoria de los procesos en una carpeta que suele ser /tmp:
    // solo lo puede leer el dueño (0600) y no se siguen enlaces simbolicos, porque otro
    // usuario podria haber dejado uno con ese nombre apuntando a un archivo nuestro.
    fd_swap = open(swap_file_path, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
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
    if (config == NULL) {
        printf("ERROR: No se pudo leer el archivo de configuracion en: %s\n", config_path);
        exit(EXIT_FAILURE);
    }
    ip_kernelmem = config_get_string_value(config, "IP_KMEM");
    puerto_kernelmem = config_get_string_value(config, "PUERTO_KMEM");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));

    swap_file_path = config_get_string_value(config, "SWAP_FILE_PATH");
    swap_file_size = config_get_int_value(config, "SWAP_FILE_SIZE");
    block_size = config_get_int_value(config, "BLOCK_SIZE");
    if (block_size <= 0 || swap_file_size < block_size) {
        printf("ERROR: BLOCK_SIZE tiene que ser mayor a 0 y entrar en SWAP_FILE_SIZE\n");
        exit(EXIT_FAILURE);
    }
}
