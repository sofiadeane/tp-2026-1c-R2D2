#include <utils/hello.h>
#include "memory_stick.h"

t_log* logger;
t_config* config;
t_log_level log_level;
char* puerto_escucha;

sem_t sem_cpus_libres;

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
    memoria = malloc(tamanio_memoria);
    memset(memoria, 0, tamanio_memoria);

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
    send(socket_kernel_memory, &tipo, sizeof(int), 0);
    send(socket_kernel_memory, &tamanio_memoria, sizeof(int), 0);

    // Enviar IP y puerto de escucha para que KM pueda informarlos a las CPUs
    int ip_len     = strlen(mi_ip) + 1;
    int puerto_len = strlen(mi_puerto) + 1;
    send(socket_kernel_memory, &ip_len,     sizeof(int), 0);
    send(socket_kernel_memory, mi_ip,       ip_len,      0);
    send(socket_kernel_memory, &puerto_len, sizeof(int), 0);
    send(socket_kernel_memory, mi_puerto,   puerto_len,  0);

    int ok;
    recv(socket_kernel_memory, &ok, sizeof(int), 0);
    log_info(logger, "## Conectado a Kernel Memory");

    // Hilo separado para atender operaciones que KM nos envíe por esta conexión
    pthread_t hilo_km;
    pthread_create(&hilo_km, NULL, manejar_operaciones_km, NULL);
    pthread_detach(hilo_km);

    /* -------- SERVIDOR PARA CPUs -------- */
    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return EXIT_FAILURE;
    }

    cpus_conectadas = list_create();
    sem_init(&sem_cpus_libres, 0, 0);

    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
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
    liberar_conexion(conexion);
}

// -------- Lógica de lectura/escritura --------

// Bucle que atiende operaciones LEER_MEMORIA y ESCRIBIR_MEMORIA sobre `socket`.
// Se usa tanto para el socket con KM como para los sockets con cada CPU.
static void atender_operaciones_memoria(int socket) {
    int cod_op;

    while ((cod_op = recibir_operacion(socket)) != -1) {
        uint32_t dir, tam;

        if (cod_op == LEER_MEMORIA) {
            // Recibir dirección física y cantidad de bytes a leer
            recv(socket, &dir, sizeof(uint32_t), MSG_WAITALL);
            recv(socket, &tam, sizeof(uint32_t), MSG_WAITALL);

            usleep(memory_delay * 1000);

            // Enviar los bytes pedidos directamente desde el buffer
            pthread_mutex_lock(&mutex_memoria);
            send(socket, &memoria[dir], tam, 0);
            pthread_mutex_unlock(&mutex_memoria);

            log_info(logger, "## Lectura de %d bytes", tam);

        } else if (cod_op == ESCRIBIR_MEMORIA) {
            // Recibir dirección física y cantidad de bytes a escribir
            recv(socket, &dir, sizeof(uint32_t), MSG_WAITALL);
            recv(socket, &tam, sizeof(uint32_t), MSG_WAITALL);

            usleep(memory_delay * 1000);

            // Escribir los bytes recibidos en el buffer
            pthread_mutex_lock(&mutex_memoria);
            recv(socket, &memoria[dir], tam, MSG_WAITALL);
            pthread_mutex_unlock(&mutex_memoria);

            int ok = 1;
            send(socket, &ok, sizeof(int), 0);

            log_info(logger, "## Escritura de %d bytes", tam);

        } else {
            log_warning(logger, "Operacion desconocida recibida: %d", cod_op);
        }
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

// Hilo lanzado por cada CPU que se conecta.
// Envía confirmación y queda en bucle atendiendo lecturas/escrituras.
static void* hilo_cpu(void* arg) {
    t_cliente* cliente = (t_cliente*)arg;

    int ok = 1;
    send(cliente->socket, &ok, sizeof(int), 0);
    log_info(logger, "## CPU %d Conectada", cliente->id);

    atender_operaciones_memoria(cliente->socket);

    log_warning(logger, "## CPU %d desconectada", cliente->id);
    close(cliente->socket);
    free(cliente->tipo);
    free(cliente);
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

        // Identificar el tipo de cliente (solo se esperan CPUs)
        int tipo;
        recv(socket_cliente, &tipo, sizeof(int), MSG_WAITALL);

        if (tipo != CPU) {
            log_warning(logger, "Conexion inesperada de tipo %d, ignorando", tipo);
            close(socket_cliente);
            continue;
        }

        t_cliente* cliente = malloc(sizeof(t_cliente));
        cliente->socket = socket_cliente;
        cliente->tipo = strdup("CPU");
        recv(socket_cliente, &cliente->id, sizeof(int), MSG_WAITALL);

        pthread_t hilo;
        pthread_create(&hilo, NULL, hilo_cpu, cliente);
        pthread_detach(hilo);
    }
}
