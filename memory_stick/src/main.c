#include <utils/hello.h>
#include "memory_stick.h"

t_log* logger;
t_config* config;
t_log_level log_level;
char* puerto_escucha;

// Buffer de datos físicos del Memory Stick
uint8_t* memoria;
int tamanio_memoria;
pthread_mutex_t mutex_memoria = PTHREAD_MUTEX_INITIALIZER;

// Socket hacia el Kernel Memory (para recibir operaciones de lectura/escritura)
int socket_kernel_memory;

// Demora simulada (ms) de cada acceso a memoria (MEMORY_DELAY)
int memory_delay;

int main(int argc, char* argv[]) {
    saludar("memory_stick");

    if (argc < 3) {
        printf("Uso: %s [Archivo Config] [Tamanio]\n", argv[0]);
        return EXIT_FAILURE;
    }

    obtener_config(argv[1]);

    logger = iniciar_logger();
    log_info(logger, "Logger Memory Sticks creado");

    // Reservar el buffer de datos en RAM (tamanio recibido por argumento, no por config)
    tamanio_memoria = atoi(argv[2]);
    if (tamanio_memoria <= 0) {
        log_error(logger, "El tamanio tiene que ser un numero mayor a 0 (se recibio '%s')", argv[2]);
        return EXIT_FAILURE;
    }
    memoria = calloc(tamanio_memoria, 1);
    if (memoria == NULL) {
        log_error(logger, "No hay memoria para un Memory Stick de %d bytes", tamanio_memoria);
        return EXIT_FAILURE;
    }

    /* -------- SERVIDOR PARA CPUs -------- */
    // Se abre antes de registrarse: en cuanto KM nos conoce, una CPU puede conectarse
    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return EXIT_FAILURE;
    }
    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);

    /* -------- REGISTRO ANTE KERNEL MEMORY -------- */
    char* ip_memKernel = config_get_string_value(config, "IP_KMEM");
    char* puerto_memKernel = config_get_string_value(config, "PUERTO_KMEM");

    socket_kernel_memory = crear_conexion(ip_memKernel, puerto_memKernel);
    if (socket_kernel_memory == -1) {
        log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s",
                  ip_memKernel, puerto_memKernel);
        return EXIT_FAILURE;
    }

    // Leer IP y puerto propios del config (KM los reenvía a las CPUs para que se conecten)
    char* mi_ip     = config_get_string_value(config, "IP");
    char* mi_puerto = config_get_string_value(config, "PUERTO_ESCUCHA");

    int tipo = MEMSTICK;
    enviar_todo(socket_kernel_memory, &tipo, sizeof(int));
    enviar_todo(socket_kernel_memory, &tamanio_memoria, sizeof(int));

    // Enviar IP y puerto de escucha para que KM pueda informarlos a las CPUs
    int ip_len     = strlen(mi_ip) + 1;
    int puerto_len = strlen(mi_puerto) + 1;
    enviar_todo(socket_kernel_memory, &ip_len,     sizeof(int));
    enviar_todo(socket_kernel_memory, mi_ip,       ip_len);
    enviar_todo(socket_kernel_memory, &puerto_len, sizeof(int));
    enviar_todo(socket_kernel_memory, mi_puerto,   puerto_len);

    int ok = 0;
    if (!recibir_todo(socket_kernel_memory, &ok, sizeof(int)) || ok != 1) {
        log_error(logger, "Kernel Memory no acepto el registro");
        return EXIT_FAILURE;
    }
    log_info(logger, "## Conectado a Kernel Memory");

    // Hilo separado para atender operaciones que KM nos envíe por esta conexión
    pthread_t hilo_km;
    pthread_create(&hilo_km, NULL, manejar_operaciones_km, NULL);
    pthread_detach(hilo_km);

    servidor_cpus(socket_servidor);

    terminar_programa(socket_servidor, logger, config);
    return EXIT_SUCCESS;
}

void obtener_config(char* config_path) {
    config = config_create(config_path);
    if (!config) {
        printf("Error al cargar la configuracion\n");
        exit(EXIT_FAILURE);
    }
    puerto_escucha = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
    memory_delay = config_get_int_value(config, "MEMORY_DELAY");
}

t_log* iniciar_logger(void) {
    t_log* nuevo_logger = log_create("memory_stick.log", "MEM_STICKS", true, log_level);
    if (nuevo_logger == NULL) {
        printf("No se pudo crear el logger Memory Sticks\n");
        exit(EXIT_FAILURE);
    }
    return nuevo_logger;
}

void terminar_programa(int conexion, t_log* logger, t_config* config) {
    log_destroy(logger);
    config_destroy(config);
    close(conexion);
}

// -------- Lógica de lectura/escritura --------

// La direccion y el tamanio llegan por la red. Se compara restando y no sumando
// (dir + tam) porque la suma de dos uint32_t puede dar la vuelta y parecer valida.
static bool rango_valido(uint32_t dir, uint32_t tam) {
    uint32_t total = (uint32_t) tamanio_memoria;
    return tam <= total && dir <= total - tam;
}

// Bucle que atiende operaciones LEER_MEMORIA y ESCRIBIR_MEMORIA sobre `socket`.
// Se usa tanto para el socket con KM como para los sockets con cada CPU.
// Vuelve cuando se corta la conexion o cuando llega un pedido invalido.
static void atender_operaciones_memoria(int socket) {
    int cod_op;

    while ((cod_op = recibir_operacion(socket)) != -1) {
        if (cod_op != LEER_MEMORIA && cod_op != ESCRIBIR_MEMORIA) {
            log_warning(logger, "Operacion desconocida recibida: %d", cod_op);
            continue;
        }

        // Recibir dirección física y cantidad de bytes
        uint32_t dir, tam;
        if (!recibir_todo(socket, &dir, sizeof(uint32_t)) ||
            !recibir_todo(socket, &tam, sizeof(uint32_t))) return;

        if (!rango_valido(dir, tam)) {
            log_error(logger, "Pedido fuera de rango (dir. %u, %u bytes): se corta la conexion", dir, tam);
            return;
        }

        // La red se usa siempre con el mutex suelto: un cliente lento no frena a los demas
        uint8_t* bytes = malloc(tam + 1);

        if (cod_op == LEER_MEMORIA) {
            usleep(memory_delay * 1000);

            pthread_mutex_lock(&mutex_memoria);
            memcpy(bytes, &memoria[dir], tam);
            pthread_mutex_unlock(&mutex_memoria);

            enviar_todo(socket, bytes, tam);
            log_info(logger, "## Lectura de %d bytes", tam);

        } else {
            if (!recibir_todo(socket, bytes, tam)) {
                free(bytes);
                return;
            }
            usleep(memory_delay * 1000);

            pthread_mutex_lock(&mutex_memoria);
            memcpy(&memoria[dir], bytes, tam);
            pthread_mutex_unlock(&mutex_memoria);

            int ok = 1;
            enviar_todo(socket, &ok, sizeof(int));
            log_info(logger, "## Escritura de %d bytes", tam);
        }
        free(bytes);
    }
}

// -------- Handler del lado KM --------

// Hilo que atiende las operaciones que KM envía sobre la conexión de registro.
void* manejar_operaciones_km(void* arg) {
    (void)arg;
    atender_operaciones_memoria(socket_kernel_memory);
    // Sin Kernel Memory no hay quien administre este Memory Stick: no tiene
    // sentido seguir corriendo (ni aceptando CPUs nuevas) con la conexion caida.
    log_error(logger, "Kernel Memory se desconecto. Finalizando Memory Stick.");
    exit(EXIT_FAILURE);
}

// -------- Servidor de CPUs --------

// Hilo lanzado por cada conexion: la identifica, confirma y queda en bucle atendiendo
// lecturas/escrituras. La identificacion se hace aca y no en el accept() para que un
// cliente que se conecta y no manda nada no deje afuera a los demas.
static void* hilo_cpu(void* arg) {
    int socket = *(int*) arg;
    free(arg);

    int tipo, id;
    if (!recibir_todo(socket, &tipo, sizeof(int)) || tipo != CPU ||
        !recibir_todo(socket, &id, sizeof(int))) {
        log_warning(logger, "Conexion que no es de una CPU, ignorando");
        close(socket);
        return NULL;
    }

    int ok = 1;
    enviar_todo(socket, &ok, sizeof(int));
    log_info(logger, "## CPU %d Conectada", id);

    atender_operaciones_memoria(socket);

    log_warning(logger, "## CPU %d desconectada", id);
    close(socket);
    return NULL;
}

// Loop principal: acepta conexiones de CPUs y lanza un hilo por cada una.
void servidor_cpus(int socket_servidor) {
    while (1) {
        int socket_cliente = accept(socket_servidor, NULL, NULL);
        if (socket_cliente < 0) {
            log_error(logger, "Error al aceptar conexion");
            continue;
        }

        int* arg = malloc(sizeof(int));
        *arg = socket_cliente;
        pthread_t hilo;
        pthread_create(&hilo, NULL, hilo_cpu, arg);
        pthread_detach(hilo);
    }
}
