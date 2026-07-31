#include <utils/hello.h>
#include "kernel_memory.h"
#include <time.h>

// usleep() puede retornar antes de lo pedido si al hilo le llega una señal (EINTR)
// mientras espera. Sin reintentar, la compactacion podria "durar" menos de
// COMPACTION_DELAY, dejando pasar menos tiempo del configurado antes de avisar FIN_COMPACTACION.
static void usleep_ei(useconds_t usec) {
    struct timespec ts;
    ts.tv_sec  = usec / 1000000;
    ts.tv_nsec = (usec % 1000000) * 1000;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) continue;
}

t_config* config;
t_log* logger;
t_log_level log_level;
char* puerto_escucha;
sem_t sem_cpus_libres;
t_list* lista_procesos;
t_list* lista_huecos;
char* allocation_strategy;
char* ruta_scripts;
int instruction_delay;
int segment_max_size;

// Lista de Memory Sticks conectados (cada uno representa una franja del espacio físico)
t_list* memory_sticks;
uint32_t memoria_total = 0;
pthread_mutex_t mutex_ms = PTHREAD_MUTEX_INITIALIZER;

// Socket del Kernel Scheduler (para enviarle notificaciones sobre la memoria)
int socket_scheduler = -1;
// Protege TODOS los sends sobre socket_scheduler: ademas del hilo de
// manejar_kernel_scheduler, los hilos de memory stick (manejar_memory_stick,
// reportar_corrupcion_memoria) tambien le mandan mensajes a KS sobre este mismo
// socket, y sin este mutex sus send() pueden intercalarse y corromper el stream.
pthread_mutex_t mutex_socket_scheduler = PTHREAD_MUTEX_INITIALIZER;

// Socket del modulo SWAP y sus parametros (informados al conectarse)
int socket_swap = -1;
int block_size_swap = 0;
int swap_total_size = 0;
t_list* lista_bloques_swap_libres;
bool bloques_swap_inicializados = false;

int compaction_delay; // ms que dura la compactacion (COMPACTION_DELAY)

// Estado de la compactacion en curso, si hay una. CREAR_SEGMENTO y
// DESSUSPENDER_PROCESO pueden pedir compactar cuando hay espacio pero
// fragmentado. Antes esto se resolvia bloqueando el hilo entero (mandar
// INICIAR_COMPACTACION y quedarse en un recv() esperando la confirmacion),
// pero mientras tanto este mismo hilo es el unico que atiende TODO lo que
// venga de KS por este socket (LEER_MEMORIA, ESCRIBIR_MEMORIA, etc) - y esas
// operaciones son justo las que necesita completar una CPU para poder
// liberarse y que KS confirme la evacuacion. Bloquearse aca era un deadlock:
// la evacuacion nunca terminaba porque dependia de un pedido que este mismo
// hilo nunca iba a leer. Ahora en cambio: se guarda que operacion quedo
// pendiente y se vuelve al loop principal para seguir atendiendo; cuando
// llega CPUS_DESALOJADAS (como una operacion mas) se retoma.
typedef enum { COMPACTACION_NINGUNA, COMPACTACION_POR_SEGMENTO, COMPACTACION_POR_DESUSPENSION } t_motivo_compactacion;

typedef struct {
    t_motivo_compactacion motivo;
    int pid;
    int id_segmento; // valido si motivo == COMPACTACION_POR_SEGMENTO
    uint32_t tamanio; // valido si motivo == COMPACTACION_POR_SEGMENTO
} t_compactacion_pendiente;

t_compactacion_pendiente compactacion_pendiente = { COMPACTACION_NINGUNA, 0, 0, 0 };

void compactar_memoria();
void consolidar_huecos(void); 

void compactar_memoria(); // forward declaration (definida mas abajo)

int main(int argc, char* argv[]) {
    saludar("kernel_memory");

    if (argc < 2) {
        printf("Uso: %s [Archivo Config]\n", argv[0]);
        return EXIT_FAILURE;
    }

    obtener_config(argv[1]);

    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
    }

    // Un typo aca (ej. "WORSE" en vez de "WORST") no matchea ni BEST ni WORST en
    // encontrar_hueco(), y el sistema queda corriendo en silencio con First Fit
    // en vez del algoritmo configurado. Avisar apenas arranca en vez de que se
    // note recien comparando resultados de una prueba de memoria.
    if (strcmp(allocation_strategy, "BEST") != 0 && strcmp(allocation_strategy, "WORST") != 0) {
        log_warning(logger, "ALLOCATION_STRATEGY='%s' no es 'BEST' ni 'WORST': encontrar_hueco "
                    "va a comportarse como First Fit (primer hueco que entre)", allocation_strategy);
    }

    memory_sticks  = list_create();
    lista_procesos = list_create();
    lista_huecos   = list_create();
    cpus_conectadas = list_create();
    sem_init(&sem_cpus_libres, 0, 0);

    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return 1;
    }

    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
    aceptar_clientes_km(socket_servidor);

    return 0;
}

void obtener_config(char* config_path) {
    config = config_create(config_path);
    if (!config) {
        printf("Error al cargar la configuracion\n");
        exit(1);
    }
    puerto_escucha       = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level            = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
    ruta_scripts         = config_get_string_value(config, "SCRIPTS_BASEPATH");
    instruction_delay    = config_get_int_value(config, "INSTRUCTION_DELAY");
    allocation_strategy  = config_get_string_value(config, "ALLOCATION_STRATEGY");
    compaction_delay     = config_get_int_value(config, "COMPACTION_DELAY");
    segment_max_size     = config_get_int_value(config, "SEGMENT_MAX_SIZE");
}

// Un pedido de LEER_MEMORIA/ESCRIBIR_MEMORIA (STDIN/STDOUT) puede llegar
// mientras el segmento en cuestion esta suspendido en SWAP: por ejemplo, un
// STDIN que tarda tanto en completarse que SUSPENSION_TIMEOUT ya movio al
// proceso a SUSP_BLOCK antes de que el usuario tipeara algo. ubicar_segmento
// resuelve (pid, dir_logica) usando el mismo esquema que la MMU de la CPU
// (numero de segmento = dir_logica / SEGMENT_MAX_SIZE) buscando primero en los
// segmentos activos (RAM) y despues en los suspendidos (SWAP).
typedef enum { UBICACION_INVALIDA, UBICACION_RAM, UBICACION_SWAP } t_tipo_ubicacion;

typedef struct {
    t_tipo_ubicacion tipo;
    uint32_t dir_fisica;                  // valido si tipo == UBICACION_RAM
    t_segmento_suspendido* suspendido;    // valido si tipo == UBICACION_SWAP
    uint32_t desplazamiento;              // valido si tipo == UBICACION_SWAP
} t_ubicacion;

t_ubicacion ubicar_segmento(int pid, uint32_t dir_logica, uint32_t tamanio) {
    t_ubicacion resultado = { UBICACION_INVALIDA, 0, NULL, 0 };

    t_proceso_km* proceso = NULL;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) { proceso = p; break; }
    }
    if (proceso == NULL) return resultado;

    int num_segmento        = dir_logica / segment_max_size;
    uint32_t desplazamiento = dir_logica % segment_max_size;

    for (int i = 0; i < list_size(proceso->segmentos); i++) {
        t_segmento* s = list_get(proceso->segmentos, i);
        if (s->id_segmento == num_segmento) {
            if (desplazamiento + tamanio > s->limite) return resultado;
            resultado.tipo       = UBICACION_RAM;
            resultado.dir_fisica = s->base + desplazamiento;
            return resultado;
        }
    }

    for (int i = 0; i < list_size(proceso->segmentos_suspendidos); i++) {
        t_segmento_suspendido* s = list_get(proceso->segmentos_suspendidos, i);
        if (s->id_segmento == num_segmento) {
            if (desplazamiento + tamanio > s->tamanio) return resultado;
            resultado.tipo           = UBICACION_SWAP;
            resultado.suspendido     = s;
            resultado.desplazamiento = desplazamiento;
            return resultado;
        }
    }

    return resultado;
}

// Lee/escribe (tamanio) bytes de un segmento suspendido a partir de
// desplazamiento, yendo directo a los bloques de SWAP (sin restaurarlo a
// memoria principal). Como SWAP solo lee/escribe bloques completos, escribir
// implica traer el bloque entero, pisar la parte que corresponde y volver a
// mandarlo (read-modify-write).
void* leer_de_segmento_suspendido(int pid, t_segmento_suspendido* suspendido, uint32_t desplazamiento, uint32_t tamanio) {
    void* resultado = malloc(tamanio);
    uint32_t leidos = 0;

    while (leidos < tamanio) {
        uint32_t offset_total    = desplazamiento + leidos;
        int indice_bloque        = offset_total / block_size_swap;
        uint32_t offset_en_bloque = offset_total % block_size_swap;
        uint32_t numero_bloque    = (uint32_t)(*(int*) list_get(suspendido->bloques_swap, indice_bloque));

        uint32_t a_leer = minimo_entre(tamanio - leidos, (uint32_t)block_size_swap - offset_en_bloque);

        int cod_op = LEER_BLOQUE_SWAP;
        send(socket_swap, &cod_op, sizeof(int), 0);
        send(socket_swap, &pid, sizeof(int), 0);
        send(socket_swap, &numero_bloque, sizeof(uint32_t), 0);
        void* bloque = malloc(block_size_swap);
        recv(socket_swap, bloque, block_size_swap, MSG_WAITALL);

        memcpy((char*)resultado + leidos, (char*)bloque + offset_en_bloque, a_leer);
        free(bloque);

        leidos += a_leer;
    }
    return resultado;
}

void escribir_en_segmento_suspendido(int pid, t_segmento_suspendido* suspendido, uint32_t desplazamiento, void* bytes, uint32_t tamanio) {
    uint32_t escritos = 0;

    while (escritos < tamanio) {
        uint32_t offset_total    = desplazamiento + escritos;
        int indice_bloque        = offset_total / block_size_swap;
        uint32_t offset_en_bloque = offset_total % block_size_swap;
        uint32_t numero_bloque    = (uint32_t)(*(int*) list_get(suspendido->bloques_swap, indice_bloque));

        uint32_t a_escribir = minimo_entre(tamanio - escritos, (uint32_t)block_size_swap - offset_en_bloque);

        int cod_op = LEER_BLOQUE_SWAP;
        send(socket_swap, &cod_op, sizeof(int), 0);
        send(socket_swap, &pid, sizeof(int), 0);
        send(socket_swap, &numero_bloque, sizeof(uint32_t), 0);
        void* bloque = malloc(block_size_swap);
        recv(socket_swap, bloque, block_size_swap, MSG_WAITALL);

        memcpy((char*)bloque + offset_en_bloque, (char*)bytes + escritos, a_escribir);

        cod_op = ESCRIBIR_BLOQUE_SWAP;
        send(socket_swap, &cod_op, sizeof(int), 0);
        send(socket_swap, &pid, sizeof(int), 0);
        send(socket_swap, &numero_bloque, sizeof(uint32_t), 0);
        send(socket_swap, bloque, block_size_swap, 0);
        free(bloque);

        int ok;
        recv(socket_swap, &ok, sizeof(int), MSG_WAITALL);

        escritos += a_escribir;
    }
}

// Atiende las operaciones que el Kernel Scheduler envía a KM.
static void manejar_kernel_scheduler(int socket) {
    socket_scheduler = socket;
    log_info(logger, "## Kernel Scheduler Conectado - FD del socket: %d", socket);

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        switch (cod_op) {
            case INICIAR_PROCESO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t* pid = list_get(datos, 0);
                char*    path = list_get(datos, 1);
                int resultado = crear_proceso((int)*pid, path);
                list_destroy_and_destroy_elements(datos, free);

                // El scheduler espera esta confirmacion antes de pasar el proceso a
                // READY: sin ella, si hay una CPU libre puede llegar a pedir el
                // contexto de este PID antes de que crear_proceso() termine de
                // agregarlo a lista_procesos (race condition).
                int cod_resp = PROCESO_INICIADO;
                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &resultado, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            case SUSPENDER_PROCESO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid = *(uint32_t*) list_get(datos, 0);
                list_destroy_and_destroy_elements(datos, free);

                suspender_proceso((int)pid);

                int cod_resp = PROCESO_SUSPENDIDO;
                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &pid, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            case DESSUSPENDER_PROCESO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid = *(uint32_t*) list_get(datos, 0);
                list_destroy_and_destroy_elements(datos, free);

                int resultado = desuspender_proceso((int)pid);

                if (resultado == -2) {
                    // Hay espacio pero fragmentado: pedirle a KS que desaloje las CPUs
                    // y seguir atendiendo. NO nos quedamos esperando aca (ver comentario
                    // en la declaracion de t_compactacion_pendiente) - retomamos este
                    // pedido cuando llegue CPUS_DESALOJADAS.
                    log_info(logger, "## Inicio de compactación");
                    compactacion_pendiente.motivo = COMPACTACION_POR_DESUSPENSION;
                    compactacion_pendiente.pid = (int)pid;

                    pthread_mutex_lock(&mutex_socket_scheduler);
                    int cod = INICIAR_COMPACTACION;
                    send(socket, &cod, sizeof(int), 0);
                    pthread_mutex_unlock(&mutex_socket_scheduler);
                    break;
                }

                // Si fue exitoso mandamos PROCESO_DESSUSPENDIDO, sino un codigo de error
                // (DESSUSPENSION_FALLIDA, nunca -1: ese valor lo usa recibir_operacion para "se cayo la conexion")
                int cod_resp = (resultado == 0) ? PROCESO_DESSUSPENDIDO : DESSUSPENSION_FALLIDA;

                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &pid, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            case CREAR_SEGMENTO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid   = *(uint32_t*) list_get(datos, 0);
                int id_seg     = *(int*)      list_get(datos, 1);
                uint32_t tam   = *(uint32_t*) list_get(datos, 2);
                list_destroy_and_destroy_elements(datos, free);

                int resultado = crear_segmento((int)pid, id_seg, tam);

                if (resultado == -2) {
                    // Hay espacio pero fragmentado: mismo mecanismo que DESSUSPENDER_PROCESO,
                    // no bloquear este hilo esperando la evacuacion.
                    log_info(logger, "## Inicio de compactación");
                    compactacion_pendiente.motivo = COMPACTACION_POR_SEGMENTO;
                    compactacion_pendiente.pid = (int)pid;
                    compactacion_pendiente.id_segmento = id_seg;
                    compactacion_pendiente.tamanio = tam;

                    pthread_mutex_lock(&mutex_socket_scheduler);
                    int cod = INICIAR_COMPACTACION;
                    send(socket, &cod, sizeof(int), 0);
                    pthread_mutex_unlock(&mutex_socket_scheduler);
                    break;
                }

                if (resultado == -3) {
                    // Sin memoria en todo el sistema: registrar el segmento como pendiente
                    // para que se cree solo cuando desuspender_proceso() encuentre hueco
                    // (KS va a mandar al proceso a SUSP_READY al recibir este resultado).
                    registrar_segmento_pendiente((int)pid, id_seg, tam);
                }

                int cod_resp = SEGMENTO_CREADO;
                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &resultado, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            case CPUS_DESALOJADAS: {
                // KS ya desalojo todas las CPUs necesarias: ahora si podemos mover
                // segmentos de lugar sin que ninguna las este leyendo/escribiendo.
                compactar_memoria();
                usleep_ei(compaction_delay * 1000);
                log_info(logger, "## Fin de compactación");

                pthread_mutex_lock(&mutex_socket_scheduler);
                int fin = FIN_COMPACTACION;
                send(socket, &fin, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);

                // Retomar el pedido que disparo la compactacion
                if (compactacion_pendiente.motivo == COMPACTACION_POR_SEGMENTO) {
                    int pid       = compactacion_pendiente.pid;
                    int id_seg    = compactacion_pendiente.id_segmento;
                    uint32_t tam  = compactacion_pendiente.tamanio;

                    int resultado = crear_segmento(pid, id_seg, tam);
                    if (resultado == -3) {
                        registrar_segmento_pendiente(pid, id_seg, tam);
                    }

                    int cod_resp = SEGMENTO_CREADO;
                    pthread_mutex_lock(&mutex_socket_scheduler);
                    send(socket, &cod_resp, sizeof(int), 0);
                    send(socket, &resultado, sizeof(int), 0);
                    pthread_mutex_unlock(&mutex_socket_scheduler);

                } else if (compactacion_pendiente.motivo == COMPACTACION_POR_DESUSPENSION) {
                    uint32_t pid = (uint32_t) compactacion_pendiente.pid;

                    int resultado = desuspender_proceso((int)pid);
                    int cod_resp = (resultado == 0) ? PROCESO_DESSUSPENDIDO : DESSUSPENSION_FALLIDA;

                    pthread_mutex_lock(&mutex_socket_scheduler);
                    send(socket, &cod_resp, sizeof(int), 0);
                    send(socket, &pid, sizeof(int), 0);
                    pthread_mutex_unlock(&mutex_socket_scheduler);
                }

                compactacion_pendiente.motivo = COMPACTACION_NINGUNA;
                break;
            }
            case ELIMINAR_SEGMENTO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid = *(uint32_t*) list_get(datos, 0);
                int id_seg   = *(int*)      list_get(datos, 1);
                list_destroy_and_destroy_elements(datos, free);

                eliminar_segmento((int)pid, id_seg);

                int cod_resp = SEGMENTO_ELIMINADO;
                int resultado = 0;
                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &resultado, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            case FIN_PROCESO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid = *(uint32_t*) list_get(datos, 0);
                list_destroy_and_destroy_elements(datos, free);
                finalizar_proceso((int)pid);
                break;
            }
            case LEER_MEMORIA: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid        = *(uint32_t*) list_get(datos, 0);
                uint32_t dir_logica = *(uint32_t*) list_get(datos, 1);
                uint32_t tam        = *(uint32_t*) list_get(datos, 2);
                list_destroy_and_destroy_elements(datos, free);

                t_ubicacion ubic = ubicar_segmento((int)pid, dir_logica, tam);
                int ok = ubic.tipo != UBICACION_INVALIDA;
                void* bytes = NULL;
                if (ubic.tipo == UBICACION_RAM) {
                    bytes = leer_de_memoria(ubic.dir_fisica, tam);
                    log_info(logger, "## PID: %d - Lectura - Dir. Física: %d - Tamaño: %d", pid, ubic.dir_fisica, tam);
                } else if (ubic.tipo == UBICACION_SWAP) {
                    bytes = leer_de_segmento_suspendido((int)pid, ubic.suspendido, ubic.desplazamiento, tam);
                    log_info(logger, "## PID: %d - Lectura - Segmento suspendido en SWAP - Tamaño: %d", pid, tam);
                } else {
                    log_error(logger, "LEER_MEMORIA: PID: %d - direccion logica %u (tam %u) invalida", pid, dir_logica, tam);
                }

                t_paquete* resp = crear_paquete();
                resp->codigo_operacion = LEER_MEMORIA;
                agregar_a_paquete(resp, &ok, sizeof(int));
                if (ok) {
                    agregar_a_paquete(resp, &tam, sizeof(uint32_t));
                    agregar_a_paquete(resp, bytes, tam);
                }
                pthread_mutex_lock(&mutex_socket_scheduler);
                enviar_paquete(resp, socket);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                eliminar_paquete(resp);
                free(bytes);
                break;
            }
            case ESCRIBIR_MEMORIA: {
                t_list* datos = recibir_paquete(socket);
                uint32_t pid        = *(uint32_t*) list_get(datos, 0);
                uint32_t dir_logica = *(uint32_t*) list_get(datos, 1);
                uint32_t tam        = *(uint32_t*) list_get(datos, 2);
                void* bytes         = list_get(datos, 3);

                t_ubicacion ubic = ubicar_segmento((int)pid, dir_logica, tam);
                int ok = ubic.tipo != UBICACION_INVALIDA;
                if (ubic.tipo == UBICACION_RAM) {
                    escribir_en_memoria(ubic.dir_fisica, bytes, tam);
                    log_info(logger, "## PID: %d - Escritura - Dir. Física: %d - Tamaño: %d", pid, ubic.dir_fisica, tam);
                } else if (ubic.tipo == UBICACION_SWAP) {
                    escribir_en_segmento_suspendido((int)pid, ubic.suspendido, ubic.desplazamiento, bytes, tam);
                    log_info(logger, "## PID: %d - Escritura - Segmento suspendido en SWAP - Tamaño: %d", pid, tam);
                } else {
                    log_error(logger, "ESCRIBIR_MEMORIA: PID: %d - direccion logica %u (tam %u) invalida", pid, dir_logica, tam);
                }
                list_destroy_and_destroy_elements(datos, free);

                int cod_resp = ESCRIBIR_MEMORIA;
                pthread_mutex_lock(&mutex_socket_scheduler);
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &ok, sizeof(int), 0);
                pthread_mutex_unlock(&mutex_socket_scheduler);
                break;
            }
            default:
                log_warning(logger, "Operacion %d no implementada en KM", cod_op);
                break;
        }
    }

    socket_scheduler = -1;
    log_warning(logger, "Kernel Scheduler desconectado");
}

// Atiende las operaciones que una CPU envía a KM (instrucciones, contexto, memoria).
static void manejar_cpu_km(int socket, int cpu_id) {
    log_info(logger, "## CPU %d Conectada", cpu_id);

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        switch (cod_op) {
            case PEDIR_INSTRUCCIONES: {
                t_list* datos_instr = recibir_paquete(socket);
                int pid      = *(int*)      list_get(datos_instr, 0);
                uint32_t pc  = *(uint32_t*) list_get(datos_instr, 1);
                list_destroy_and_destroy_elements(datos_instr, free);

                char* instruccion = obtener_instruccion(pid, pc);

                int dummy_op = PEDIR_INSTRUCCIONES;
                send(socket, &dummy_op, sizeof(int), 0);

                if (instruccion != NULL) {
                    log_info(logger, "## PID: %d - Obtener instrucción: %d - Instrucción: %s", pid, pc, instruccion);
                    int length = strlen(instruccion) + 1;
                    send(socket, &length, sizeof(int), 0);
                    send(socket, instruccion, length, 0);
                    free(instruccion);
                } else {
                    int length = 0;
                    send(socket, &length, sizeof(int), 0);
                }
                break;
            }
            case PEDIR_CONTEXTO: {
                t_list* datos_ctx = recibir_paquete(socket);
                int pid_pedido = *(int*) list_get(datos_ctx, 0);
                list_destroy_and_destroy_elements(datos_ctx, free);

                t_proceso_km* proc = NULL;
                for (int i = 0; i < list_size(lista_procesos); i++) {
                    t_proceso_km* p = list_get(lista_procesos, i);
                    if (p->pid == pid_pedido) { proc = p; break; }
                }

                if (proc != NULL) {
                    int cant_seg = list_size(proc->segmentos);
                    int total = sizeof(t_registros_cpu) + sizeof(int) + cant_seg * sizeof(t_segmento);
                    send(socket, &total, sizeof(int), 0);
                    send(socket, &(proc->contexto), sizeof(t_registros_cpu), 0);
                    send(socket, &cant_seg, sizeof(int), 0);
                    for (int i = 0; i < cant_seg; i++) {
                        t_segmento* seg = list_get(proc->segmentos, i);
                        send(socket, seg, sizeof(t_segmento), 0);
                    }
                } else {
                    log_error(logger, "PEDIR_CONTEXTO: No se encontro el PID: %d", pid_pedido);
                    int zero = 0;
                    send(socket, &zero, sizeof(int), 0);
                }
                break;
            }

            case GUARDAR_CONTEXTO: {
                t_list* datos_gc = recibir_paquete(socket);
                int pid_guardar          = *(int*)            list_get(datos_gc, 0);
                t_registros_cpu* ctx_cpu = (t_registros_cpu*) list_get(datos_gc, 1);

                t_proceso_km* proc = NULL;
                for (int i = 0; i < list_size(lista_procesos); i++) {
                    t_proceso_km* p = list_get(lista_procesos, i);
                    if (p->pid == pid_guardar) { proc = p; break; }
                }

                if (proc != NULL) {
                    memcpy(&(proc->contexto), ctx_cpu, sizeof(t_registros_cpu));
                    log_debug(logger, "Contexto actualizado para PID: %d", pid_guardar);
                } else {
                    log_error(logger, "GUARDAR_CONTEXTO: No se encontro el PID: %d", pid_guardar);
                }
                list_destroy_and_destroy_elements(datos_gc, free);
                break;
            }
            default:
                log_warning(logger, "Operacion %d no reconocida de CPU %d", cod_op, cpu_id);
                break;
        }
    }

    log_info(logger, "## CPU %d desconectada", cpu_id);
}

//  ---------------------- Loop de aceptar conexiones ---------------------

// Struct para pasar los argumentos identificados al hilo de cada cliente
typedef struct {
    int socket;
    int tipo;
    int id;      // cpu_id (para CPU)
    int tamanio; // bytes del Memory Stick (para MEMSTICK)
} t_args_cliente;

static void manejar_memory_stick(int socket, int tamanio);

static void* hilo_cliente(void* arg) {
    t_args_cliente* args = (t_args_cliente*)arg;

    switch (args->tipo) {
        case MEMSTICK:
            // manejar_memory_stick envía su propio OK tras registrarse
            manejar_memory_stick(args->socket, args->tamanio);
            // no cerramos el socket: leer_de_memoria/escribir_en_memoria lo siguen usando
            free(args);
            return NULL;
        case KS: {
            int ok = 1;
            send(args->socket, &ok, sizeof(int), 0);
            manejar_kernel_scheduler(args->socket);
            break;
        }
        case CPU: {
            int ok = 1;
            send(args->socket, &ok, sizeof(int), 0);
            // Enviar lista de Memory Sticks para que la CPU se conecte directamente a cada uno
            pthread_mutex_lock(&mutex_ms);
            int n = list_size(memory_sticks);
            send(args->socket, &n, sizeof(int), 0);
            for (int i = 0; i < n; i++) {
                t_memory_stick_info* ms = list_get(memory_sticks, i);
                int ip_len     = strlen(ms->ip) + 1;
                int puerto_len = strlen(ms->puerto) + 1;
                send(args->socket, &ip_len,      sizeof(int), 0);
                send(args->socket, ms->ip,        ip_len,     0);
                send(args->socket, &puerto_len,  sizeof(int), 0);
                send(args->socket, ms->puerto,    puerto_len, 0);
                send(args->socket, &ms->tamanio, sizeof(int), 0);
            }
            pthread_mutex_unlock(&mutex_ms);
            manejar_cpu_km(args->socket, args->id);
            break;
        }
        case SWAP: {
            int ok = 1;
            send(args->socket, &ok, sizeof(int), 0);
            socket_swap = args->socket;
            log_info(logger, "## SWAP conectado");
            free(args); // no cerramos el socket: queda guardado en socket_swap para usarlo despues
            return NULL;
        }
        default:
            log_warning(logger, "Tipo de cliente desconocido: %d", args->tipo);
            break;
    }

    close(args->socket);
    free(args);
    return NULL;
}


//  -------------------------Gestión de Memory Sticks-------------------------


// Dado una dirección física global, devuelve el Memory Stick al que pertenece
// y guarda en *dir_local la dirección relativa dentro de ese Memory Stick.
// Ejemplo: dir_fisica=1100, MS1.dir_inicio=1024 → dir_local=76
t_memory_stick_info* encontrar_memory_stick(uint32_t dir_fisica, uint32_t* dir_local) {
    pthread_mutex_lock(&mutex_ms);// bloqueo la lista para q nadie me la modifique mientras la leo

    for (int i = 0; i < list_size(memory_sticks); i++) { //recorro la lista a ver en que mem stick deberia estar 
        t_memory_stick_info* memStick = list_get(memory_sticks, i);
        if (dir_fisica >= memStick->dir_inicio &&
            dir_fisica <  memStick->dir_inicio + memStick->tamanio) { // si esta en este memStick...
            *dir_local = dir_fisica - memStick->dir_inicio; //... calculo la dir local para q sepan dnd buscar dentro del ms...
            pthread_mutex_unlock(&mutex_ms);
            return memStick; //....y finalmente aviso q memStick era
        }
    }

    pthread_mutex_unlock(&mutex_ms);
    log_error(logger, "Direccion fisica %d fuera del rango de memoria (%d bytes totales)",
              dir_fisica, memoria_total);
    return NULL;
}

// Se llama cuando se detecta que un Memory Stick se desconecto, ya sea porque
// un recv/send puntual fallo (leer_de_memoria/escribir_en_memoria) o porque el
// hilo de vigilancia (hilo_vigilar_memory_stick) lo detecto estando ocioso.
// Idempotente: si dos hilos lo detectan casi al mismo tiempo, solo el primero
// que logra sacarlo de memory_sticks reporta el BSOD; el resto no hace nada.
void reportar_corrupcion_memoria(t_memory_stick_info* memStick) {
    pthread_mutex_lock(&mutex_ms);
    bool encontrado = false;
    for (int i = 0; i < list_size(memory_sticks); i++) {
        if (list_get(memory_sticks, i) == memStick) {
            list_remove(memory_sticks, i);
            encontrado = true;
            break;
        }
    }
    if (encontrado) memoria_total -= memStick->tamanio;
    pthread_mutex_unlock(&mutex_ms);

    if (!encontrado) return; // ya fue reportado por otro hilo

    log_error(logger, "## Memory Stick (dir. inicio %d) desconectado: CORRUPCION DE MEMORIA",
              memStick->dir_inicio);

    if (socket_scheduler != -1) {
        int cod_op = CORRUPCION_MEMORIA;
        pthread_mutex_lock(&mutex_socket_scheduler);
        send(socket_scheduler, &cod_op, sizeof(int), 0);
        pthread_mutex_unlock(&mutex_socket_scheduler);
    }
}

// Vigila pasivamente la conexion de un Memory Stick mientras esta ocioso (sin
// lecturas/escrituras en curso), para detectar su desconexion aunque nadie le
// este pidiendo datos. Usa MSG_PEEK: mira si hay bytes o si el socket se cerro
// sin sacarlos de la cola, para no robarle datos a una lectura/escritura real
// que este en curso en simultaneo (ese era el bug del watcher viejo).
static void* hilo_vigilar_memory_stick(void* arg) {
    t_memory_stick_info* memStick = (t_memory_stick_info*) arg;
    char probe;

    while (1) {
        usleep_ei(500 * 1000);

        ssize_t r = recv(memStick->socket, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            reportar_corrupcion_memoria(memStick);
            return NULL;
        }

        // Si ya fue reportado por otro camino (una lectura/escritura real que
        // fallo mientras esperabamos), dejar de vigilar.
        pthread_mutex_lock(&mutex_ms);
        bool sigue_conectado = false;
        for (int i = 0; i < list_size(memory_sticks); i++) {
            if (list_get(memory_sticks, i) == memStick) { sigue_conectado = true; break; }
        }
        pthread_mutex_unlock(&mutex_ms);
        if (!sigue_conectado) return NULL;
    }
}

// Lee (tamanio) bytes desde la dirección física global
// Si el rango cruza dos memSticks, hace dos pedidos distintos y concatena los resultados.
void* leer_de_memoria(uint32_t dir_fisica, uint32_t tamanio) {
    void* resultado = malloc(tamanio);
    uint32_t leidos = 0;

    while (leidos < tamanio) {
        uint32_t dir_local;
        //en cada iteracion chequea si tiene q cambiar d memstick
        t_memory_stick_info* memStick = encontrar_memory_stick(dir_fisica + leidos, &dir_local); 
        if (!memStick) { 
            free(resultado);
            return NULL;
        }

        // Necesito calcular cuantos bytes podemos leer de este Memory Stick sin pasarme 
        uint32_t disponibles = memStick->tamanio - dir_local;
        uint32_t a_leer      = minimo_entre(tamanio - leidos, disponibles); //me frena si lo que queda x leer cruza un memStick

        pthread_mutex_lock(&memStick->mutex); // bloqueo el mstick para q nadie me lo modifique mientras leo

        int cod_op = LEER_MEMORIA;
        send(memStick->socket, &cod_op,    sizeof(int),      0);
        send(memStick->socket, &dir_local, sizeof(uint32_t), 0);
        send(memStick->socket, &a_leer,    sizeof(uint32_t), 0);
        int recibidos = recv(memStick->socket, resultado + leidos, a_leer, MSG_WAITALL);

        pthread_mutex_unlock(&memStick->mutex);

        if (recibidos <= 0) {
            reportar_corrupcion_memoria(memStick);
            free(resultado);
            return NULL;
        }

        leidos += a_leer;
    }

    return resultado;
}

// Escribe (tamanio) bytes en la dirección física global
// Si el rango cruza dos memSticks, divide el pedido en dos.
void escribir_en_memoria(uint32_t dir_fisica, void* bytes, uint32_t tamanio) {
    uint32_t escritos = 0;

    while (escritos < tamanio) {
        uint32_t dir_local;
        //en cada iteracion chequea si tiene q cambiar d memstick
        t_memory_stick_info* memStick = encontrar_memory_stick(dir_fisica + escritos, &dir_local);
        if (!memStick) return;

        uint32_t disponibles = memStick->tamanio - dir_local;
        uint32_t a_escribir  = minimo_entre(tamanio - escritos, disponibles);

        pthread_mutex_lock(&memStick->mutex);

        int cod_op = ESCRIBIR_MEMORIA;
        send(memStick->socket, &cod_op,     sizeof(int),      0);
        send(memStick->socket, &dir_local,  sizeof(uint32_t), 0);
        send(memStick->socket, &a_escribir, sizeof(uint32_t), 0);
        send(memStick->socket, bytes + escritos, a_escribir,  0);

        int ok;
        int recibidos = recv(memStick->socket, &ok, sizeof(int), MSG_WAITALL);

        pthread_mutex_unlock(&memStick->mutex);

        if (recibidos <= 0) {
            reportar_corrupcion_memoria(memStick);
            return;
        }

        escritos += a_escribir;
    }
}
// ----------------------- Handlers por tipo de cliente ----------------------- //

// Registra un Memory Stick en la lista y queda bloqueado hasta q se desconecte.
// Al desconectarse, notifica al scheduler que tira BSOD → CORRUPCION_MEMORIA.
static void manejar_memory_stick(int socket, int tamanio) {
    t_memory_stick_info* memStick = malloc(sizeof(t_memory_stick_info));
    memStick->socket  = socket;
    memStick->tamanio = (uint32_t)tamanio;
    pthread_mutex_init(&memStick->mutex, NULL);

    // Recibir IP y puerto de escucha del MS (para poder informarlos a las CPUs)
    int ip_len = 0;
    recv(socket, &ip_len, sizeof(int), MSG_WAITALL);
    recv(socket, memStick->ip, ip_len, MSG_WAITALL);
    int puerto_len = 0;
    recv(socket, &puerto_len, sizeof(int), MSG_WAITALL);
    recv(socket, memStick->puerto, puerto_len, MSG_WAITALL);

    pthread_mutex_lock(&mutex_ms);
    memStick->dir_inicio = memoria_total;
    memoria_total       += memStick->tamanio;
    list_add(memory_sticks, memStick);

    // Registrar el espacio del MS como hueco libre
    t_hueco* nuevo_hueco = malloc(sizeof(t_hueco));
    nuevo_hueco->base   = memStick->dir_inicio;
    nuevo_hueco->limite = memStick->tamanio;
    list_add(lista_huecos, nuevo_hueco);

    // <-- AGREGADO: Unifica los Memory Sticks contiguos a medida que se conectan
    consolidar_huecos();

    pthread_mutex_unlock(&mutex_ms);

    log_info(logger, "## Memory Stick de %d bytes Conectada", memStick->tamanio);
    log_info(logger, "## Memory Stick en %s:%s (dir. %d - %d)",
             memStick->ip, memStick->puerto,
             memStick->dir_inicio,
             memStick->dir_inicio + memStick->tamanio - 1);

    // Confirmar al Memory Stick que quedo registrado
    int ok = 1;
    send(socket, &ok, sizeof(int), 0);

    // Notificar al scheduler: "ojo q hay más memoria disponible"
    if (socket_scheduler != -1) {
        int cod_op = NUEVA_MEMORIA_DISPONIBLE;
        pthread_mutex_lock(&mutex_socket_scheduler);
        send(socket_scheduler, &cod_op, sizeof(int), 0);
        pthread_mutex_unlock(&mutex_socket_scheduler);
    }

    // leer_de_memoria/escribir_en_memoria detectan la desconexion ellas mismas
    // (recv <= 0) mientras hay operaciones en curso; este hilo cubre el caso en
    // que el Memory Stick se desconecta estando ocioso.
    pthread_t hilo_vigilancia;
    pthread_create(&hilo_vigilancia, NULL, hilo_vigilar_memory_stick, memStick);
    pthread_detach(hilo_vigilancia);
}

// Loop principal: acepta conexiones de Memory Sticks, CPUs y el Kernel Scheduler.
// Cada conexión se atiende en su propio hilo.
void aceptar_clientes_km(int socket_servidor) {
    while (1) {
        int socket_cliente = accept(socket_servidor, NULL, NULL);
        if (socket_cliente < 0) {
            log_error(logger, "Error al aceptar conexion");
            continue;
        }

        // El cliente se identifica enviando su tipo primero
        int tipo;
        recv(socket_cliente, &tipo, sizeof(int), MSG_WAITALL);

        t_args_cliente* args = malloc(sizeof(t_args_cliente));
        args->socket  = socket_cliente;
        args->tipo    = tipo;
        args->id      = -1;
        args->tamanio = 0;

        switch (tipo) {
            case CPU:
                recv(socket_cliente, &args->id, sizeof(int), MSG_WAITALL);
                log_info(logger, "## CPU %d identificada", args->id);
                break;
            case KS:
                log_info(logger, "## Kernel Scheduler identificado");
                break;
            case MEMSTICK:
                recv(socket_cliente, &args->tamanio, sizeof(int), MSG_WAITALL);
                log_info(logger, "## Memory Stick de %d bytes identificado", args->tamanio);
                break;
            case SWAP:
                recv(socket_cliente, &block_size_swap, sizeof(int), MSG_WAITALL);
                recv(socket_cliente, &swap_total_size, sizeof(int), MSG_WAITALL);
                log_info(logger, "## SWAP identificado (bloques de %d bytes, %d bytes totales)",
                         block_size_swap, swap_total_size);
                break;
            default:
                log_warning(logger, "Tipo de conexion desconocido: %d, ignorando", tipo);
                close(socket_cliente);
                free(args);
                continue;
        }

        pthread_t hilo;
        pthread_create(&hilo, NULL, hilo_cliente, args);
        pthread_detach(hilo);
    }
}

// <-- AGREGADO: Función para ordenar los huecos por dirección física ascendente
bool ordenar_por_base(void* a, void* b) {
    return ((t_hueco*)a)->base < ((t_hueco*)b)->base;
}

// <-- AGREGADO: Consolida huecos libres adyacentes y los ordena (soluciona Best y Worst Fit)
void consolidar_huecos(void) {
    if (list_size(lista_huecos) < 2) return;

    // 1. Ordenar por dirección física ascendente (soluciona el bug del empate en Best Fit)
    list_sort(lista_huecos, ordenar_por_base);

    // 2. Unificar huecos adyacentes (soluciona la doble compactación en Worst Fit)
    int i = 0;
    while (i < list_size(lista_huecos) - 1) {
        t_hueco* actual = list_get(lista_huecos, i);
        t_hueco* siguiente = list_get(lista_huecos, i + 1);

        // Si donde termina el actual empieza exactamente el siguiente:
        if (actual->base + actual->limite == siguiente->base) {
            actual->limite += siguiente->limite;
            list_remove(lista_huecos, i + 1);
            free(siguiente);
        } else {
            i++;
        }
    }
}

t_hueco* encontrar_hueco(uint32_t tamano) {
    t_hueco* hueco_elegido = NULL;

    for (int i = 0; i < list_size(lista_huecos); i++) {
        t_hueco* hueco_actual = list_get(lista_huecos, i);

        if (hueco_actual->limite >= tamano) {
            if (hueco_elegido == NULL) {
                hueco_elegido = hueco_actual;
            } else {
                if (strcmp(allocation_strategy, "BEST") == 0) {
                    if (hueco_actual->limite < hueco_elegido->limite) {
                        hueco_elegido = hueco_actual;
                    }
                } else if (strcmp(allocation_strategy, "WORST") == 0) {
                    if (hueco_actual->limite > hueco_elegido->limite) {
                        hueco_elegido = hueco_actual;
                    }
                }
            }
        }
    }
    return hueco_elegido;
}

int crear_proceso(int pid, char* path) {
    // Resolver el path completo igual que en obtener_instruccion:
    // si es absoluto lo usamos directo, si es relativo le anteponemos SCRIPTS_BASEPATH
    char path_completo[512];
    if (path[0] == '/') {
        strncpy(path_completo, path, sizeof(path_completo) - 1);
        path_completo[sizeof(path_completo) - 1] = '\0';
    } else {
        snprintf(path_completo, sizeof(path_completo), "%s/%s", ruta_scripts, path);
    }

    // Validar el archivo de pseudocodigo antes de seguir.
    // Si el path esta mal, queremos saberlo apenas llega el INICIAR_PROCESO
    // y no recien cuando la CPU pide la primera instruccion.
    FILE* f = fopen(path_completo, "r");
    if (f == NULL) {
        log_error(logger, "## PID: %d - Archivo de pseudocodigo no encontrado: %s (%s)", pid, path_completo, strerror(errno));
    } else {
        // Verificar que el archivo no esta vacio (un archivo vacio indica que algo salio mal)
        fseek(f, 0, SEEK_END);
        long tamanio_archivo = ftell(f);
        fclose(f);

        if (tamanio_archivo == 0) {
            log_warning(logger, "## PID: %d - Archivo de pseudocodigo vacio: %s", pid, path_completo);
        } else {
            log_info(logger, "## PID: %d - Archivo de pseudocodigo OK: %s (%ld bytes)", pid, path_completo, tamanio_archivo);
        }
    }

    t_proceso_km* nuevo_proceso = malloc(sizeof(t_proceso_km));
    memset(nuevo_proceso, 0, sizeof(t_proceso_km));
    nuevo_proceso->pid = pid;
    nuevo_proceso->path = string_duplicate(path);
    nuevo_proceso->segmentos = list_create();
    nuevo_proceso->segmentos_suspendidos = list_create();

    list_add(lista_procesos, nuevo_proceso);

    log_info(logger, "## PID: %d - Proceso Creado", pid);
    return 0;
}

// Mueve todos los segmentos activos al inicio de la memoria fisica, sin huecos entre ellos.
// Actualiza las bases en las tablas de segmentos de todos los procesos.
// Al terminar, lista_huecos queda como un unico hueco al final.
void compactar_memoria() {
    // Recolectar todos los segmentos de todos los procesos
    typedef struct { t_proceso_km* proc; t_segmento* seg; } t_seg_ref;

    int total = 0;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        total += list_size(((t_proceso_km*)list_get(lista_procesos, i))->segmentos);
    }

    // <-- CORREGIDO: Evita retornar sin unificar la lista si la memoria se vació de segmentos
    if (total == 0) {
        list_destroy_and_destroy_elements(lista_huecos, free);
        lista_huecos = list_create();
        if (memoria_total > 0) {
            t_hueco* hueco = malloc(sizeof(t_hueco));
            hueco->base   = 0;
            hueco->limite = memoria_total;
            list_add(lista_huecos, hueco);
        }
        return;
    }

    t_seg_ref* refs = malloc(sizeof(t_seg_ref) * total);
    int k = 0;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        for (int j = 0; j < list_size(p->segmentos); j++) {
            refs[k].proc = p;
            refs[k].seg  = list_get(p->segmentos, j);
            k++;
        }
    }

    // Ordenar por base actual (bubble sort, n es chico en un TP)
    for (int i = 0; i < total - 1; i++) {
        for (int j = 0; j < total - i - 1; j++) {
            if (refs[j].seg->base > refs[j+1].seg->base) {
                t_seg_ref tmp = refs[j];
                refs[j] = refs[j+1];
                refs[j+1] = tmp;
            }
        }
    }

    // Mover cada segmento hacia el inicio si no esta ya en su lugar
    uint32_t cursor = 0;
    for (int i = 0; i < total; i++) {
        t_segmento* seg = refs[i].seg;
        if (seg->base != cursor) {
            void* datos = leer_de_memoria(seg->base, seg->limite);
            if (datos != NULL) {
                escribir_en_memoria(cursor, datos, seg->limite);
                free(datos);
            }
            log_info(logger, "## Compactacion: segmento %d del PID: %d movido de %d a %d",
                     seg->id_segmento, refs[i].proc->pid, seg->base, cursor);
            seg->base = cursor;
        }
        cursor += seg->limite;
    }
    free(refs);

    // Reemplazar lista_huecos por un unico hueco al final
    list_destroy_and_destroy_elements(lista_huecos, free);
    lista_huecos = list_create();
    if (cursor < memoria_total) {
        t_hueco* hueco = malloc(sizeof(t_hueco));
        hueco->base   = cursor;
        hueco->limite = memoria_total - cursor;
        list_add(lista_huecos, hueco);
    }
}

int crear_segmento(int pid, int id_seg, uint32_t tamano) {
    if (tamano > (uint32_t) segment_max_size) {
        log_error(logger, "crear_segmento: PID: %d - tamano %d supera SEGMENT_MAX_SIZE (%d)",
                  pid, tamano, segment_max_size);
        return -1;
    }

    t_hueco* hueco = encontrar_hueco(tamano);

    if (hueco != NULL) {
        t_segmento* nuevo_segmento = malloc(sizeof(t_segmento));
        nuevo_segmento->id_segmento = id_seg;
        nuevo_segmento->base        = hueco->base;
        nuevo_segmento->limite      = tamano;

        t_proceso_km* proceso = NULL;
        for (int i = 0; i < list_size(lista_procesos); i++) {
            t_proceso_km* p = list_get(lista_procesos, i);
            if (p->pid == pid) { proceso = p; break; }
        }
        if (proceso == NULL) {
            log_error(logger, "crear_segmento: PID: %d no encontrado", pid);
            free(nuevo_segmento);
            return -1;
        }
        list_add(proceso->segmentos, nuevo_segmento);

        hueco->base   += tamano;
        hueco->limite -= tamano;
        if (hueco->limite == 0) {
            list_remove_element(lista_huecos, hueco);
            free(hueco);
        }

        log_info(logger, "## PID: %d - Segmento Creado %d - Tamaño: %d", pid, id_seg, tamano);
        return 0;
    } else {
        // Sin hueco contiguo suficiente: verificar si hay espacio total para compactar
        uint32_t libre_total = 0;
        for (int i = 0; i < list_size(lista_huecos); i++) {
            libre_total += ((t_hueco*)list_get(lista_huecos, i))->limite;
        }
        if (libre_total >= tamano) {
            return -2; // hay espacio pero fragmentado → compactar
        }
        return -3; // sin memoria suficiente en todo el sistema (ni compactando entra)
    }
}

// Registra el segmento que no se pudo crear por falta de memoria como "pendiente":
// una entrada mas en segmentos_suspendidos, igual que un segmento real movido a SWAP,
// pero sin bloques que restaurar (nunca llego a existir en ningun lado). De este modo
// desuspender_proceso() lo crea con la misma logica de siempre en cuanto haya hueco,
// sin necesitar codigo aparte.
void registrar_segmento_pendiente(int pid, int id_seg, uint32_t tamano) {
    t_proceso_km* proceso = NULL;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) { proceso = p; break; }
    }
    if (proceso == NULL) {
        log_error(logger, "registrar_segmento_pendiente: PID: %d no encontrado", pid);
        return;
    }

    t_segmento_suspendido* pendiente = malloc(sizeof(t_segmento_suspendido));
    pendiente->id_segmento = id_seg;
    pendiente->tamanio     = tamano;
    pendiente->bloques_swap = list_create();
    list_add(proceso->segmentos_suspendidos, pendiente);
}

void eliminar_segmento(int pid, int id_seg) {
    t_proceso_km* proceso = NULL;

    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) {
            proceso = p;
            break;
        }
    }

    if (proceso == NULL) {
        log_error(logger, "eliminar_segmento: No se encontro el proceso con PID: %d", pid);
        return; 
    }

    t_segmento* segmento_a_eliminar = NULL;
    int index_segmento = -1;

    for (int i = 0; i < list_size(proceso->segmentos); i++) {
        t_segmento* seg = list_get(proceso->segmentos, i);
        if (seg->id_segmento == id_seg) {
            segmento_a_eliminar = seg;
            index_segmento = i;
            break;
        }
    }

    if (segmento_a_eliminar == NULL) {
        log_error(logger, "eliminar_segmento: No se encontro el segmento %d en el PID: %d", id_seg, pid);
        return;
    }

    list_remove(proceso->segmentos, index_segmento);

    t_hueco* nuevo_hueco = malloc(sizeof(t_hueco));
    nuevo_hueco->base = segmento_a_eliminar->base;
    nuevo_hueco->limite = segmento_a_eliminar->limite;

    list_add(lista_huecos, nuevo_hueco);

    free(segmento_a_eliminar);

    consolidar_huecos(); // <-- AGREGADO: Consolida y ordena al eliminar segmento

    log_info(logger, "## PID: %d - Segmento %d eliminado. Espacio liberado (Base: %d, Tamaño: %d)",
             pid, id_seg, nuevo_hueco->base, nuevo_hueco->limite);
}

void finalizar_proceso(int pid) {
    t_proceso_km* proceso = NULL;
    int index_proceso = -1;

    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) {
            proceso = p;
            index_proceso = i;
            break;
        }
    }

    if (proceso == NULL) {
        log_error(logger, "finalizar_proceso: No se encontro el proceso con PID: %d", pid);
        return;
    }

    list_remove(lista_procesos, index_proceso);

    while (!list_is_empty(proceso->segmentos)) {
        t_segmento* seg = list_remove(proceso->segmentos, 0);
        
        t_hueco* nuevo_hueco = malloc(sizeof(t_hueco));
        nuevo_hueco->base = seg->base;
        nuevo_hueco->limite = seg->limite;
        list_add(lista_huecos, nuevo_hueco);

        free(seg);
    }
    list_destroy(proceso->segmentos);

    if (proceso->segmentos_suspendidos != NULL) {
        while (!list_is_empty(proceso->segmentos_suspendidos)) {
            t_segmento_suspendido* susp = list_remove(proceso->segmentos_suspendidos, 0);
            
            while (!list_is_empty(susp->bloques_swap)) {
                int* nro_bloque = list_remove(susp->bloques_swap, 0);
                liberar_bloque_swap(*nro_bloque);
                free(nro_bloque);
            }
            list_destroy(susp->bloques_swap);
            free(susp);
        }
        list_destroy(proceso->segmentos_suspendidos);
    }

    free(proceso->path);
    free(proceso);

    consolidar_huecos(); // <-- AGREGADO: Consolida y ordena al finalizar el proceso

    log_info(logger, "## PID: %d - Proceso Finalizado y estructuras liberadas", pid);
}

char* obtener_instruccion(int pid, uint32_t pc) {
    t_proceso_km* proceso = NULL;

    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) {
            proceso = p;
            break;
        }
    }

    if (proceso == NULL) {
        log_error(logger, "obtener_instruccion: No se encontro el PID: %d", pid);
        return NULL;
    }

    char path_completo[512];
    if (proceso->path[0] == '/') {
        strncpy(path_completo, proceso->path, sizeof(path_completo) - 1);
        path_completo[sizeof(path_completo) - 1] = '\0';
    } else {
        snprintf(path_completo, sizeof(path_completo), "%s/%s", ruta_scripts, proceso->path);
    }

    FILE* archivo = fopen(path_completo, "r");
    if (archivo == NULL) {
        log_error(logger, "No se pudo abrir el archivo de pseudocodigo: %s (%s)", path_completo, strerror(errno));
        return NULL;
    }

    char linea[256];
    uint32_t linea_actual = 0;
    char* instruccion_encontrada = NULL;

    while (fgets(linea, sizeof(linea), archivo) != NULL) {
        if (linea_actual == pc) {
            linea[strcspn(linea, "\n")] = 0; 
            instruccion_encontrada = string_duplicate(linea);
            break;
        }
        linea_actual++;
    }
    fclose(archivo);

    usleep(instruction_delay * 1000); 

    return instruccion_encontrada;
}

void inicializar_bloques_swap() {
    lista_bloques_swap_libres = list_create();

    int total_bloques = swap_total_size / block_size_swap;
    for (int i = 0; i < total_bloques; i++) {
        int* numero_bloque = malloc(sizeof(int));
        *numero_bloque = i;
        list_add(lista_bloques_swap_libres, numero_bloque);
    }

    bloques_swap_inicializados = true;
    log_info(logger, "SWAP inicializado: %d bloques de %d bytes disponibles", total_bloques, block_size_swap);
}

int obtener_bloque_libre() {
    if (!bloques_swap_inicializados) {
        inicializar_bloques_swap();
    }

    if (list_is_empty(lista_bloques_swap_libres)) {
        log_error(logger, "No hay bloques de SWAP libres");
        return -1;
    }

    int* numero_bloque = list_remove(lista_bloques_swap_libres, 0);
    int valor = *numero_bloque;
    free(numero_bloque);
    return valor;
}

void liberar_bloque_swap(int numero_bloque) {
    int* nuevo = malloc(sizeof(int));
    *nuevo = numero_bloque;
    list_add(lista_bloques_swap_libres, nuevo);
}

void suspender_proceso(int pid) {
    t_proceso_km* proceso = NULL;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) {
            proceso = p;
            break;
        }
    }

    if (proceso == NULL) {
        log_error(logger, "No se encontro el proceso %d para suspender", pid);
        return;
    }

    while (!list_is_empty(proceso->segmentos)) {
        t_segmento* segmento = list_remove(proceso->segmentos, 0);

        t_segmento_suspendido* suspendido = malloc(sizeof(t_segmento_suspendido));
        suspendido->id_segmento = segmento->id_segmento;
        suspendido->tamanio = segmento->limite;
        suspendido->bloques_swap = list_create();

        uint32_t movidos = 0;
        while (movidos < segmento->limite) {
            uint32_t a_mover = minimo_entre(segmento->limite - movidos, (uint32_t)block_size_swap);

            void* datos = leer_de_memoria(segmento->base + movidos, a_mover);

            void* bloque = malloc(block_size_swap);
            memset(bloque, 0, block_size_swap);
            memcpy(bloque, datos, a_mover);
            free(datos);

            int numero_bloque = obtener_bloque_libre();
            uint32_t numero_bloque_u = (uint32_t)numero_bloque;

            int cod_op = ESCRIBIR_BLOQUE_SWAP;
            send(socket_swap, &cod_op, sizeof(int), 0);
            send(socket_swap, &pid, sizeof(int), 0);
            send(socket_swap, &numero_bloque_u, sizeof(uint32_t), 0);
            send(socket_swap, bloque, block_size_swap, 0);
            free(bloque);

            int ok;
            recv(socket_swap, &ok, sizeof(int), MSG_WAITALL);

            int* numero_guardado = malloc(sizeof(int));
            *numero_guardado = numero_bloque;
            list_add(suspendido->bloques_swap, numero_guardado);

            movidos += a_mover;
        }

        list_add(proceso->segmentos_suspendidos, suspendido);

        t_hueco* hueco = malloc(sizeof(t_hueco));
        hueco->base = segmento->base;
        hueco->limite = segmento->limite;
        list_add(lista_huecos, hueco);

        free(segmento);
    }

    consolidar_huecos(); // <-- AGREGADO: Consolida y ordena al suspender el proceso

    log_info(logger, "## PID: %d - Proceso suspendido", pid);
}

int desuspender_proceso(int pid) {
    t_proceso_km* proceso = NULL;
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) {
            proceso = p;
            break;
        }
    }

    if (proceso == NULL) {
        log_error(logger, "No se encontro el proceso %d para des-suspender", pid);
        return -1;
    }

    while (!list_is_empty(proceso->segmentos_suspendidos)) {
        t_segmento_suspendido* suspendido = list_get(proceso->segmentos_suspendidos, 0);

        t_hueco* hueco = encontrar_hueco(suspendido->tamanio);
        if (hueco == NULL) {
            // Puede que el espacio libre alcance pero este fragmentado en varios huecos
            // chicos (lista_huecos no fusiona huecos adyacentes al liberarse). En ese
            // caso avisamos al llamador para que compacte y reintente, en vez de dejar
            // al proceso suspendido para siempre pudiendo caber.
            uint32_t libre_total = 0;
            for (int i = 0; i < list_size(lista_huecos); i++) {
                libre_total += ((t_hueco*)list_get(lista_huecos, i))->limite;
            }
            if (libre_total >= suspendido->tamanio) {
                return -2; // hay espacio pero fragmentado -> compactar y reintentar
            }
            log_warning(logger, "No hay espacio para des-suspender el segmento %d del PID: %d, se deja suspendido",
                        suspendido->id_segmento, pid);
            return -1;
        }

        list_remove(proceso->segmentos_suspendidos, 0);

        t_segmento* segmento = malloc(sizeof(t_segmento));
        segmento->id_segmento = suspendido->id_segmento;
        segmento->base = hueco->base;
        segmento->limite = suspendido->tamanio;

        hueco->base += suspendido->tamanio;
        hueco->limite -= suspendido->tamanio;

        uint32_t restaurados = 0;
        while (!list_is_empty(suspendido->bloques_swap)) {
            int* numero_bloque = list_remove(suspendido->bloques_swap, 0);
            uint32_t numero_bloque_u = (uint32_t)(*numero_bloque);

            int cod_op = LEER_BLOQUE_SWAP;
            send(socket_swap, &cod_op, sizeof(int), 0);
            send(socket_swap, &pid, sizeof(int), 0);
            send(socket_swap, &numero_bloque_u, sizeof(uint32_t), 0);

            void* bloque = malloc(block_size_swap);
            recv(socket_swap, bloque, block_size_swap, MSG_WAITALL);

            uint32_t a_escribir = minimo_entre(suspendido->tamanio - restaurados, (uint32_t)block_size_swap);
            escribir_en_memoria(segmento->base + restaurados, bloque, a_escribir);
            free(bloque);

            liberar_bloque_swap(*numero_bloque);
            free(numero_bloque);

            restaurados += a_escribir;
        }

        list_add(proceso->segmentos, segmento);

        list_destroy(suspendido->bloques_swap);
        free(suspendido);
    }

    log_info(logger, "## PID: %d - Proceso des-suspendido", pid);
    return 0;
}