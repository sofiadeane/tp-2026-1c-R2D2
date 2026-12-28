#include <utils/hello.h>
#include "kernel_memory.h"
#include <sys/stat.h>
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
t_list* lista_procesos;
t_list* lista_huecos;
char* allocation_strategy;
char* ruta_scripts;
int instruction_delay;
int segment_max_size;

// Protege lista_procesos, lista_huecos, las tablas de segmentos y los datos de SWAP.
// Solo el hilo que atiende a Kernel Scheduler crea, mueve o borra segmentos y procesos;
// los hilos de las CPUs los leen y los de los Memory Sticks agregan huecos. Por eso ese
// hilo puede leer sin el mutex, pero lo toma para modificar, y no lo retiene mientras
// lee o escribe memoria (que es lento).
// Si hacen falta los dos, se toma primero este y despues mutex_ms.
pthread_mutex_t mutex_procesos = PTHREAD_MUTEX_INITIALIZER;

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
//
// Es una lista para no perder ninguno si llega otro pedido antes de compactar.
typedef struct {
    op_code operacion; // CREAR_SEGMENTO o DESSUSPENDER_PROCESO
    int pid;
    int id_segmento;   // solo para CREAR_SEGMENTO
    uint32_t tamanio;  // solo para CREAR_SEGMENTO
} t_pedido_en_espera;

t_list* pedidos_en_espera;

void compactar_memoria(void);
void consolidar_huecos(void);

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

    char* base = realpath(ruta_scripts, NULL);
    if (base == NULL) {
        log_error(logger, "SCRIPTS_BASEPATH no existe: %s (%s)", ruta_scripts, strerror(errno));
        return 1;
    }
    ruta_scripts = base;

    if (segment_max_size <= 0) {
        log_error(logger, "SEGMENT_MAX_SIZE tiene que ser mayor a 0");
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
    pedidos_en_espera = list_create();
    lista_bloques_swap_libres = list_create();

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

static t_proceso_km* buscar_proceso(int pid) {
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* p = list_get(lista_procesos, i);
        if (p->pid == pid) return p;
    }
    return NULL;
}

// Se compara restando: desplazamiento + tamanio puede dar la vuelta (son uint32_t) y un
// tamaño enorme pareceria entrar en el segmento.
static bool entra_en_segmento(uint32_t desplazamiento, uint32_t tamanio, uint32_t limite) {
    return tamanio <= limite && desplazamiento <= limite - tamanio;
}

t_ubicacion ubicar_segmento(int pid, uint32_t dir_logica, uint32_t tamanio) {
    t_ubicacion resultado = { UBICACION_INVALIDA, 0, NULL, 0 };

    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso == NULL) return resultado;

    int num_segmento        = dir_logica / segment_max_size;
    uint32_t desplazamiento = dir_logica % segment_max_size;

    for (int i = 0; i < list_size(proceso->segmentos); i++) {
        t_segmento* s = list_get(proceso->segmentos, i);
        if (s->id_segmento == num_segmento) {
            if (!entra_en_segmento(desplazamiento, tamanio, s->limite)) return resultado;
            resultado.tipo       = UBICACION_RAM;
            resultado.dir_fisica = s->base + desplazamiento;
            return resultado;
        }
    }

    for (int i = 0; i < list_size(proceso->segmentos_suspendidos); i++) {
        t_segmento_suspendido* s = list_get(proceso->segmentos_suspendidos, i);
        if (s->id_segmento == num_segmento) {
            if (!entra_en_segmento(desplazamiento, tamanio, s->tamanio)) return resultado;
            if (list_is_empty(s->bloques_swap)) return resultado; // pendiente: todavia no existe
            resultado.tipo           = UBICACION_SWAP;
            resultado.suspendido     = s;
            resultado.desplazamiento = desplazamiento;
            return resultado;
        }
    }

    return resultado;
}

// ---------------- Bloques de SWAP ----------------

static bool hay_swap(void) {
    pthread_mutex_lock(&mutex_procesos);
    bool conectado = socket_swap != -1;
    pthread_mutex_unlock(&mutex_procesos);
    return conectado;
}

// Si se corta en la mitad de un pedido, lo que llegue despues ya no se puede interpretar:
// se deja de usar ese SWAP.
static bool swap_perdido(void) {
    pthread_mutex_lock(&mutex_procesos);
    log_error(logger, "## SWAP desconectado");
    close(socket_swap);
    socket_swap = -1;
    pthread_mutex_unlock(&mutex_procesos);
    return false;
}

static bool enviar_pedido_swap(int cod_op, int pid, int numero_bloque) {
    return enviar_todo(socket_swap, &cod_op, sizeof(int)) &&
           enviar_todo(socket_swap, &pid, sizeof(int)) &&
           enviar_todo(socket_swap, &numero_bloque, sizeof(int));
}

static bool leer_bloque_swap(int pid, int numero_bloque, void* bloque) {
    if (!hay_swap()) return false;
    if (enviar_pedido_swap(LEER_BLOQUE_SWAP, pid, numero_bloque) &&
        recibir_todo(socket_swap, bloque, block_size_swap)) return true;
    return swap_perdido();
}

static bool escribir_bloque_swap(int pid, int numero_bloque, void* bloque) {
    int ok;
    if (!hay_swap()) return false;
    if (enviar_pedido_swap(ESCRIBIR_BLOQUE_SWAP, pid, numero_bloque) &&
        enviar_todo(socket_swap, bloque, block_size_swap) &&
        recibir_todo(socket_swap, &ok, sizeof(int)) && ok == 1) return true;
    return swap_perdido();
}

// Lee/escribe (tamanio) bytes de un segmento suspendido a partir de
// desplazamiento, yendo directo a los bloques de SWAP (sin restaurarlo a
// memoria principal). Como SWAP solo lee/escribe bloques completos, escribir
// implica traer el bloque entero, pisar la parte que corresponde y volver a
// mandarlo (read-modify-write). Si SWAP se cae devuelven NULL / false.
void* leer_de_segmento_suspendido(int pid, t_segmento_suspendido* suspendido, uint32_t desplazamiento, uint32_t tamanio) {
    char* resultado = malloc(tamanio + 1);
    char* bloque = malloc(block_size_swap);
    uint32_t leidos = 0;
    bool salio_bien = true;

    while (salio_bien && leidos < tamanio) {
        uint32_t offset_total     = desplazamiento + leidos;
        uint32_t offset_en_bloque = offset_total % block_size_swap;
        int numero_bloque         = *(int*) list_get(suspendido->bloques_swap, offset_total / block_size_swap);
        uint32_t a_leer = minimo_entre(tamanio - leidos, (uint32_t)block_size_swap - offset_en_bloque);

        salio_bien = leer_bloque_swap(pid, numero_bloque, bloque);
        if (salio_bien) memcpy(resultado + leidos, bloque + offset_en_bloque, a_leer);
        leidos += a_leer;
    }

    free(bloque);
    if (!salio_bien) {
        free(resultado);
        return NULL;
    }
    return resultado;
}

bool escribir_en_segmento_suspendido(int pid, t_segmento_suspendido* suspendido, uint32_t desplazamiento, void* bytes, uint32_t tamanio) {
    char* bloque = malloc(block_size_swap);
    uint32_t escritos = 0;
    bool salio_bien = true;

    while (salio_bien && escritos < tamanio) {
        uint32_t offset_total     = desplazamiento + escritos;
        uint32_t offset_en_bloque = offset_total % block_size_swap;
        int numero_bloque         = *(int*) list_get(suspendido->bloques_swap, offset_total / block_size_swap);
        uint32_t a_escribir = minimo_entre(tamanio - escritos, (uint32_t)block_size_swap - offset_en_bloque);

        salio_bien = leer_bloque_swap(pid, numero_bloque, bloque);
        if (salio_bien) {
            memcpy(bloque + offset_en_bloque, (char*)bytes + escritos, a_escribir);
            salio_bien = escribir_bloque_swap(pid, numero_bloque, bloque);
        }
        escritos += a_escribir;
    }

    free(bloque);
    return salio_bien;
}

// ---------------- Mensajes hacia Kernel Scheduler ----------------

// Los avisos tambien salen de los hilos de los Memory Sticks: codigo y dato tienen que
// viajar juntos, por eso se mandan dentro del mismo mutex.
static void avisar_scheduler(int cod_op) {
    pthread_mutex_lock(&mutex_socket_scheduler);
    if (socket_scheduler != -1) enviar_todo(socket_scheduler, &cod_op, sizeof(int));
    pthread_mutex_unlock(&mutex_socket_scheduler);
}

static void responder_scheduler(int cod_op, int valor) {
    int mensaje[] = { cod_op, valor };
    pthread_mutex_lock(&mutex_socket_scheduler);
    if (socket_scheduler != -1) enviar_todo(socket_scheduler, mensaje, sizeof(mensaje));
    pthread_mutex_unlock(&mutex_socket_scheduler);
}

// Intenta cumplir un CREAR_SEGMENTO o un DESSUSPENDER_PROCESO y responde. Si hay espacio
// pero fragmentado, guarda el pedido y le pide a KS que desaloje las CPUs: se retoma con
// esta misma funcion cuando llega CPUS_DESALOJADAS.
static void atender_pedido_de_espacio(t_pedido_en_espera pedido) {
    bool es_segmento = pedido.operacion == CREAR_SEGMENTO;
    int resultado = es_segmento ? crear_segmento(pedido.pid, pedido.id_segmento, pedido.tamanio)
                                : desuspender_proceso(pedido.pid);

    if (resultado == -2) {
        t_pedido_en_espera* copia = malloc(sizeof(t_pedido_en_espera));
        *copia = pedido;
        list_add(pedidos_en_espera, copia);
        if (list_size(pedidos_en_espera) == 1) { // si ya habia otro, el desalojo ya esta pedido
            log_info(logger, "## Inicio de compactación");
            avisar_scheduler(INICIAR_COMPACTACION);
        }
        return;
    }

    if (es_segmento) {
        // Sin memoria en todo el sistema: registrar el segmento como pendiente para que se
        // cree solo cuando desuspender_proceso() encuentre hueco (KS va a mandar al
        // proceso a SUSP_READY al recibir este resultado).
        if (resultado == -3) registrar_segmento_pendiente(pedido.pid, pedido.id_segmento, pedido.tamanio);
        responder_scheduler(SEGMENTO_CREADO, resultado);
    } else {
        responder_scheduler(resultado == 0 ? PROCESO_DESSUSPENDIDO : DESSUSPENSION_FALLIDA, pedido.pid);
    }
}

static void atender_lectura(int pid, uint32_t dir_logica, uint32_t tam) {
    t_ubicacion ubic = ubicar_segmento(pid, dir_logica, tam);
    void* bytes = NULL;
    if (ubic.tipo == UBICACION_RAM) {
        bytes = leer_de_memoria(ubic.dir_fisica, tam);
        log_info(logger, "## PID: %d - Lectura - Dir. Física: %d - Tamaño: %d", pid, ubic.dir_fisica, tam);
    } else if (ubic.tipo == UBICACION_SWAP) {
        bytes = leer_de_segmento_suspendido(pid, ubic.suspendido, ubic.desplazamiento, tam);
        log_info(logger, "## PID: %d - Lectura - Segmento suspendido en SWAP - Tamaño: %d", pid, tam);
    } else {
        log_error(logger, "LEER_MEMORIA: PID: %d - direccion logica %u (tam %u) invalida", pid, dir_logica, tam);
    }

    int ok = bytes != NULL;
    t_paquete* resp = crear_paquete();
    resp->codigo_operacion = LEER_MEMORIA;
    agregar_a_paquete(resp, &ok, sizeof(int));
    if (ok) {
        agregar_a_paquete(resp, &tam, sizeof(uint32_t));
        agregar_a_paquete(resp, bytes, tam);
    }
    pthread_mutex_lock(&mutex_socket_scheduler);
    enviar_paquete(resp, socket_scheduler);
    pthread_mutex_unlock(&mutex_socket_scheduler);
    eliminar_paquete(resp);
    free(bytes);
}

static void atender_escritura(int pid, uint32_t dir_logica, uint32_t tam, void* bytes) {
    t_ubicacion ubic = ubicar_segmento(pid, dir_logica, tam);
    bool ok = false;
    if (ubic.tipo == UBICACION_RAM) {
        ok = escribir_en_memoria(ubic.dir_fisica, bytes, tam);
        log_info(logger, "## PID: %d - Escritura - Dir. Física: %d - Tamaño: %d", pid, ubic.dir_fisica, tam);
    } else if (ubic.tipo == UBICACION_SWAP) {
        ok = escribir_en_segmento_suspendido(pid, ubic.suspendido, ubic.desplazamiento, bytes, tam);
        log_info(logger, "## PID: %d - Escritura - Segmento suspendido en SWAP - Tamaño: %d", pid, tam);
    } else {
        log_error(logger, "ESCRIBIR_MEMORIA: PID: %d - direccion logica %u (tam %u) invalida", pid, dir_logica, tam);
    }
    responder_scheduler(ESCRIBIR_MEMORIA, ok);
}

// Campos que lleva cada operacion de Kernel Scheduler (ver recibir_campos). NULL si no
// se conoce la operacion.
static const char* formato_de_operacion(int cod_op) {
    switch (cod_op) {
        case INICIAR_PROCESO:      return "is";   // pid, path
        case SUSPENDER_PROCESO:    return "i";    // pid
        case DESSUSPENDER_PROCESO: return "i";    // pid
        case FIN_PROCESO:          return "i";    // pid
        case CREAR_SEGMENTO:       return "iii";  // pid, id, tamaño
        case ELIMINAR_SEGMENTO:    return "ii";   // pid, id
        case LEER_MEMORIA:         return "iii";  // pid, direccion logica, tamaño
        case ESCRIBIR_MEMORIA:     return "iiib"; // pid, direccion logica, tamaño, bytes
        default:                   return NULL;
    }
}

// KS ya desalojo todas las CPUs: ahora si podemos mover segmentos de lugar sin que
// ninguna los este leyendo/escribiendo.
static void compactar_y_retomar(void) {
    compactar_memoria();
    usleep_ei(compaction_delay * 1000);
    log_info(logger, "## Fin de compactación");
    avisar_scheduler(FIN_COMPACTACION);

    t_list* a_retomar = pedidos_en_espera;
    pedidos_en_espera = list_create();
    for (int i = 0; i < list_size(a_retomar); i++) {
        atender_pedido_de_espacio(*(t_pedido_en_espera*) list_get(a_retomar, i));
    }
    list_destroy_and_destroy_elements(a_retomar, free);
}

// Atiende las operaciones que el Kernel Scheduler envía a KM.
static void manejar_kernel_scheduler(int socket) {
    log_info(logger, "## Kernel Scheduler Conectado - FD del socket: %d", socket);

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        if (cod_op == CPUS_DESALOJADAS) { // la unica que no trae datos
            compactar_y_retomar();
            continue;
        }

        const char* formato = formato_de_operacion(cod_op);
        t_list* datos = formato == NULL ? NULL : recibir_campos(socket, formato);
        if (datos == NULL) {
            log_error(logger, "Operacion %d desconocida o mal formada de Kernel Scheduler", cod_op);
            break;
        }
        int pid = *(int*) list_get(datos, 0);

        switch (cod_op) {
            case INICIAR_PROCESO:
                // El scheduler espera esta confirmacion antes de pasar el proceso a
                // READY: sin ella, si hay una CPU libre puede llegar a pedir el
                // contexto de este PID antes de que crear_proceso() termine de
                // agregarlo a lista_procesos (race condition).
                responder_scheduler(PROCESO_INICIADO, crear_proceso(pid, list_get(datos, 1)));
                break;
            case SUSPENDER_PROCESO:
                // Si no se pudo mover a SWAP sus segmentos siguen en memoria, que es un
                // estado valido: al des-suspenderlo no va a haber nada para traer.
                suspender_proceso(pid);
                responder_scheduler(PROCESO_SUSPENDIDO, pid);
                break;
            case DESSUSPENDER_PROCESO:
                atender_pedido_de_espacio((t_pedido_en_espera) { .operacion = cod_op, .pid = pid });
                break;
            case CREAR_SEGMENTO:
                atender_pedido_de_espacio((t_pedido_en_espera) {
                    .operacion   = cod_op,
                    .pid         = pid,
                    .id_segmento = *(int*)      list_get(datos, 1),
                    .tamanio     = *(uint32_t*) list_get(datos, 2)
                });
                break;
            case ELIMINAR_SEGMENTO:
                eliminar_segmento(pid, *(int*) list_get(datos, 1));
                responder_scheduler(SEGMENTO_ELIMINADO, 0);
                break;
            case FIN_PROCESO:
                finalizar_proceso(pid);
                break;
            case LEER_MEMORIA:
                atender_lectura(pid, *(uint32_t*) list_get(datos, 1), *(uint32_t*) list_get(datos, 2));
                break;
            case ESCRIBIR_MEMORIA:
                atender_escritura(pid, *(uint32_t*) list_get(datos, 1), *(uint32_t*) list_get(datos, 2),
                                  list_get(datos, 3));
                break;
        }
        list_destroy_and_destroy_elements(datos, free);
    }

    log_warning(logger, "Kernel Scheduler desconectado");
}

static void enviar_instruccion(int socket, int pid, uint32_t pc) {
    char* instruccion = obtener_instruccion(pid, pc);

    // Largo 0 significa que el script no tiene una instruccion en esa posicion
    int length = instruccion == NULL ? 0 : strlen(instruccion) + 1;
    int encabezado[] = { PEDIR_INSTRUCCIONES, length };
    enviar_todo(socket, encabezado, sizeof(encabezado));

    if (instruccion != NULL) {
        log_info(logger, "## PID: %d - Obtener instrucción: %d - Instrucción: %s", pid, pc, instruccion);
        enviar_todo(socket, instruccion, length);
        free(instruccion);
    }
}

// Tamaño total, registros, cantidad de segmentos y segmentos. Tamaño 0 si no existe el PID.
static void enviar_contexto(int socket, int pid) {
    t_registros_cpu contexto;
    t_segmento segmentos[MAX_SEGMENTOS];
    int cantidad = 0;

    pthread_mutex_lock(&mutex_procesos);
    t_proceso_km* proceso = buscar_proceso(pid);
    bool existe = proceso != NULL;
    if (existe) {
        contexto = proceso->contexto;
        cantidad = list_size(proceso->segmentos);
        for (int i = 0; i < cantidad; i++) segmentos[i] = *(t_segmento*) list_get(proceso->segmentos, i);
    }
    pthread_mutex_unlock(&mutex_procesos);

    int total = 0;
    if (!existe) {
        log_error(logger, "PEDIR_CONTEXTO: No se encontro el PID: %d", pid);
        enviar_todo(socket, &total, sizeof(int));
        return;
    }
    total = sizeof(t_registros_cpu) + sizeof(int) + cantidad * sizeof(t_segmento);
    enviar_todo(socket, &total, sizeof(int));
    enviar_todo(socket, &contexto, sizeof(t_registros_cpu));
    enviar_todo(socket, &cantidad, sizeof(int));
    enviar_todo(socket, segmentos, cantidad * sizeof(t_segmento));
}

static void actualizar_contexto(int pid, t_registros_cpu* contexto) {
    pthread_mutex_lock(&mutex_procesos);
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso != NULL) proceso->contexto = *contexto;
    pthread_mutex_unlock(&mutex_procesos);

    if (proceso == NULL) log_error(logger, "GUARDAR_CONTEXTO: No se encontro el PID: %d", pid);
}

// Le informa a una CPU a que Memory Sticks conectarse. Se copia la lista para no retener
// el mutex mientras se manda por la red.
static void enviar_memory_sticks(int socket) {
    t_memory_stick_info copia[MAX_MS];

    pthread_mutex_lock(&mutex_ms);
    int n = list_size(memory_sticks);
    for (int i = 0; i < n; i++) copia[i] = *(t_memory_stick_info*) list_get(memory_sticks, i);
    pthread_mutex_unlock(&mutex_ms);

    enviar_todo(socket, &n, sizeof(int));
    for (int i = 0; i < n; i++) {
        int ip_len     = strlen(copia[i].ip) + 1;
        int puerto_len = strlen(copia[i].puerto) + 1;
        enviar_todo(socket, &ip_len, sizeof(int));
        enviar_todo(socket, copia[i].ip, ip_len);
        enviar_todo(socket, &puerto_len, sizeof(int));
        enviar_todo(socket, copia[i].puerto, puerto_len);
        enviar_todo(socket, &copia[i].tamanio, sizeof(int));
    }
}

// Atiende las operaciones que una CPU envía a KM (instrucciones, contexto, memoria).
static void manejar_cpu_km(int socket, int cpu_id) {
    log_info(logger, "## CPU %d Conectada", cpu_id);

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        if (cod_op == PEDIR_MEMORY_STICKS) { // la unica que no trae datos
            enviar_memory_sticks(socket);
            continue;
        }

        t_list* datos = NULL;
        if (cod_op == PEDIR_INSTRUCCIONES) datos = recibir_campos(socket, "ii"); // pid, pc
        if (cod_op == PEDIR_CONTEXTO)      datos = recibir_campos(socket, "i");  // pid
        if (cod_op == GUARDAR_CONTEXTO)    datos = recibir_campos(socket, "ir"); // pid, registros
        if (datos == NULL) {
            log_error(logger, "Operacion %d desconocida o mal formada de CPU %d", cod_op, cpu_id);
            break;
        }
        int pid = *(int*) list_get(datos, 0);

        if (cod_op == PEDIR_INSTRUCCIONES) {
            enviar_instruccion(socket, pid, *(uint32_t*) list_get(datos, 1));
        } else if (cod_op == PEDIR_CONTEXTO) {
            enviar_contexto(socket, pid);
        } else {
            // La CPU espera el ok antes de soltar el proceso: asi, si sigue en otra CPU,
            // esa ya encuentra el contexto nuevo.
            int ok = 1;
            actualizar_contexto(pid, list_get(datos, 1));
            enviar_todo(socket, &ok, sizeof(int));
        }
        list_destroy_and_destroy_elements(datos, free);
    }

    log_info(logger, "## CPU %d desconectada", cpu_id);
}

//  ---------------------- Loop de aceptar conexiones ---------------------

static bool manejar_memory_stick(int socket);
static void liberar_espacio(uint32_t base, uint32_t limite);

// Hay un solo Kernel Scheduler: aceptar otro dejaria al primero sin respuestas.
static bool registrar_scheduler(int socket) {
    pthread_mutex_lock(&mutex_socket_scheduler);
    bool es_el_unico = socket_scheduler == -1;
    if (es_el_unico) socket_scheduler = socket;
    pthread_mutex_unlock(&mutex_socket_scheduler);
    return es_el_unico;
}

static void olvidar_scheduler(void) {
    pthread_mutex_lock(&mutex_socket_scheduler);
    socket_scheduler = -1;
    pthread_mutex_unlock(&mutex_socket_scheduler);
}

static bool registrar_swap(int socket) {
    int tamanio_bloque, tamanio_total;
    if (!recibir_todo(socket, &tamanio_bloque, sizeof(int)) ||
        !recibir_todo(socket, &tamanio_total, sizeof(int))) return false;
    if (tamanio_bloque <= 0 || tamanio_bloque > MAX_BUFFER || tamanio_total < tamanio_bloque) {
        log_error(logger, "SWAP informa tamanios invalidos: bloques de %d bytes, %d en total",
                  tamanio_bloque, tamanio_total);
        return false;
    }

    pthread_mutex_lock(&mutex_procesos);
    bool es_el_unico = block_size_swap == 0;
    if (es_el_unico) {
        block_size_swap = tamanio_bloque;
        swap_total_size = tamanio_total;
        inicializar_bloques_swap();
        int ok = 1;
        enviar_todo(socket, &ok, sizeof(int));
        socket_swap = socket;
    }
    pthread_mutex_unlock(&mutex_procesos);
    return es_el_unico;
}

// Atiende a un cliente desde que se conecta. Se identifica aca y no en el accept() para
// que un cliente que se conecta y no manda nada no deje afuera a los demas.
static void* hilo_cliente(void* arg) {
    int socket = *(int*) arg;
    free(arg);

    int tipo;
    int ok = 1;
    bool cerrar = true;
    if (!recibir_todo(socket, &tipo, sizeof(int))) tipo = -1;

    switch (tipo) {
        case CPU: {
            int id;
            if (!recibir_todo(socket, &id, sizeof(int))) break;
            log_info(logger, "## CPU %d identificada", id);
            enviar_todo(socket, &ok, sizeof(int));
            enviar_memory_sticks(socket);
            manejar_cpu_km(socket, id);
            break;
        }
        case KS:
            log_info(logger, "## Kernel Scheduler identificado");
            if (!registrar_scheduler(socket)) {
                log_error(logger, "Ya hay un Kernel Scheduler conectado, se rechaza el nuevo");
                break;
            }
            pthread_mutex_lock(&mutex_socket_scheduler);
            enviar_todo(socket, &ok, sizeof(int));
            pthread_mutex_unlock(&mutex_socket_scheduler);
            manejar_kernel_scheduler(socket);
            olvidar_scheduler();
            break;
        case MEMSTICK:
            // el socket queda abierto: leer_de_memoria/escribir_en_memoria lo siguen usando
            cerrar = !manejar_memory_stick(socket);
            break;
        case SWAP:
            // el socket queda abierto y guardado en socket_swap
            cerrar = !registrar_swap(socket);
            if (!cerrar) log_info(logger, "## SWAP conectado");
            break;
        default:
            log_warning(logger, "Tipo de conexion desconocido: %d, ignorando", tipo);
            break;
    }

    if (cerrar) close(socket);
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
            dir_fisica -  memStick->dir_inicio < memStick->tamanio) { // si esta en este memStick...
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

    avisar_scheduler(CORRUPCION_MEMORIA);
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

static bool enviar_pedido_ms(int socket, int cod_op, uint32_t dir_local, uint32_t tamanio) {
    return enviar_todo(socket, &cod_op, sizeof(int)) &&
           enviar_todo(socket, &dir_local, sizeof(uint32_t)) &&
           enviar_todo(socket, &tamanio, sizeof(uint32_t));
}

// Lee (tamanio) bytes desde la dirección física global
// Si el rango cruza dos memSticks, hace dos pedidos distintos y concatena los resultados.
void* leer_de_memoria(uint32_t dir_fisica, uint32_t tamanio) {
    char* resultado = malloc(tamanio + 1);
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

        bool salio_bien = enviar_pedido_ms(memStick->socket, LEER_MEMORIA, dir_local, a_leer) &&
                          recibir_todo(memStick->socket, resultado + leidos, a_leer);

        pthread_mutex_unlock(&memStick->mutex);

        if (!salio_bien) {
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
bool escribir_en_memoria(uint32_t dir_fisica, void* bytes, uint32_t tamanio) {
    uint32_t escritos = 0;

    while (escritos < tamanio) {
        uint32_t dir_local;
        //en cada iteracion chequea si tiene q cambiar d memstick
        t_memory_stick_info* memStick = encontrar_memory_stick(dir_fisica + escritos, &dir_local);
        if (!memStick) return false;

        uint32_t disponibles = memStick->tamanio - dir_local;
        uint32_t a_escribir  = minimo_entre(tamanio - escritos, disponibles);

        pthread_mutex_lock(&memStick->mutex);

        int ok;
        bool salio_bien = enviar_pedido_ms(memStick->socket, ESCRIBIR_MEMORIA, dir_local, a_escribir) &&
                          enviar_todo(memStick->socket, (char*)bytes + escritos, a_escribir) &&
                          recibir_todo(memStick->socket, &ok, sizeof(int));

        pthread_mutex_unlock(&memStick->mutex);

        if (!salio_bien) {
            reportar_corrupcion_memoria(memStick);
            return false;
        }

        escritos += a_escribir;
    }
    return true;
}
// ----------------------- Handlers por tipo de cliente ----------------------- //

// Registra un Memory Stick y suma su espacio como hueco libre. Al desconectarse se le
// avisa al scheduler, que tira BSOD → CORRUPCION_MEMORIA.
static bool manejar_memory_stick(int socket) {
    int tamanio;
    t_memory_stick_info* memStick = calloc(1, sizeof(t_memory_stick_info));

    // Tamaño, y la IP y puerto de escucha para poder informarlos a las CPUs
    if (!recibir_todo(socket, &tamanio, sizeof(int)) || tamanio <= 0 ||
        !recibir_cadena(socket, memStick->ip, sizeof(memStick->ip)) ||
        !recibir_cadena(socket, memStick->puerto, sizeof(memStick->puerto))) {
        log_error(logger, "Memory Stick con datos invalidos, se rechaza");
        free(memStick);
        return false;
    }
    memStick->socket  = socket;
    memStick->tamanio = (uint32_t)tamanio;
    pthread_mutex_init(&memStick->mutex, NULL);

    pthread_mutex_lock(&mutex_procesos);
    pthread_mutex_lock(&mutex_ms);
    bool hay_lugar = list_size(memory_sticks) < MAX_MS && memStick->tamanio <= UINT32_MAX - memoria_total;
    if (hay_lugar) {
        memStick->dir_inicio = memoria_total;
        memoria_total       += memStick->tamanio;
        list_add(memory_sticks, memStick);
        liberar_espacio(memStick->dir_inicio, memStick->tamanio);
    }
    pthread_mutex_unlock(&mutex_ms);
    pthread_mutex_unlock(&mutex_procesos);

    if (!hay_lugar) {
        log_error(logger, "No se pueden conectar mas Memory Sticks");
        free(memStick);
        return false;
    }

    log_info(logger, "## Memory Stick de %d bytes Conectada", memStick->tamanio);
    log_info(logger, "## Memory Stick en %s:%s (dir. %d - %d)",
             memStick->ip, memStick->puerto,
             memStick->dir_inicio,
             memStick->dir_inicio + memStick->tamanio - 1);

    // Confirmar al Memory Stick que quedo registrado
    int ok = 1;
    enviar_todo(socket, &ok, sizeof(int));

    // Notificar al scheduler: "ojo q hay más memoria disponible"
    avisar_scheduler(NUEVA_MEMORIA_DISPONIBLE);

    // leer_de_memoria/escribir_en_memoria detectan la desconexion ellas mismas
    // (recv <= 0) mientras hay operaciones en curso; este hilo cubre el caso en
    // que el Memory Stick se desconecta estando ocioso.
    pthread_t hilo_vigilancia;
    pthread_create(&hilo_vigilancia, NULL, hilo_vigilar_memory_stick, memStick);
    pthread_detach(hilo_vigilancia);
    return true;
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

        int* arg = malloc(sizeof(int));
        *arg = socket_cliente;
        pthread_t hilo;
        pthread_create(&hilo, NULL, hilo_cliente, arg);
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

// Devuelve una franja de memoria a la lista de huecos.
static void liberar_espacio(uint32_t base, uint32_t limite) {
    t_hueco* hueco = malloc(sizeof(t_hueco));
    hueco->base   = base;
    hueco->limite = limite;
    list_add(lista_huecos, hueco);
    consolidar_huecos();
}

// Ocupa el comienzo de un hueco y devuelve la base. Si lo usa entero, el hueco desaparece.
static uint32_t ocupar_hueco(t_hueco* hueco, uint32_t tamanio) {
    uint32_t base = hueco->base;
    hueco->base   += tamanio;
    hueco->limite -= tamanio;
    if (hueco->limite == 0) {
        list_remove_element(lista_huecos, hueco);
        free(hueco);
    }
    return base;
}

static uint32_t espacio_libre_total(void) {
    uint32_t total = 0;
    for (int i = 0; i < list_size(lista_huecos); i++) {
        total += ((t_hueco*)list_get(lista_huecos, i))->limite;
    }
    return total;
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

// Devuelve el path real del script, o NULL si no existe o esta fuera de SCRIPTS_BASEPATH.
// El nombre lo elige el proceso que hace INIT_PROC: sin este control, "../../algo" o un
// path absoluto leerian cualquier archivo de la maquina. realpath() resuelve los ".." y
// los enlaces simbolicos, asi que alcanza con comparar el comienzo.
static char* resolver_script(char* path) {
    char* pedido = path[0] == '/' ? string_duplicate(path)
                                  : string_from_format("%s/%s", ruta_scripts, path);
    char* real = realpath(pedido, NULL);
    free(pedido);
    if (real == NULL) return NULL;

    size_t largo_base = strlen(ruta_scripts);
    struct stat datos;
    if (strncmp(real, ruta_scripts, largo_base) != 0 || real[largo_base] != '/' ||
        stat(real, &datos) != 0 || !S_ISREG(datos.st_mode)) {
        free(real);
        return NULL;
    }
    return real;
}

// Devuelve 0, o -1 si no se puede crear (script inexistente o no permitido, PID repetido).
int crear_proceso(int pid, char* path) {
    char* path_real = resolver_script(path);
    if (path_real == NULL) {
        log_error(logger, "## PID: %d - Archivo de pseudocodigo inexistente o fuera de SCRIPTS_BASEPATH: %s", pid, path);
        return -1;
    }

    t_proceso_km* nuevo_proceso = calloc(1, sizeof(t_proceso_km));
    nuevo_proceso->pid = pid;
    nuevo_proceso->path = path_real;
    nuevo_proceso->segmentos = list_create();
    nuevo_proceso->segmentos_suspendidos = list_create();

    pthread_mutex_lock(&mutex_procesos);
    bool repetido = buscar_proceso(pid) != NULL;
    if (!repetido) list_add(lista_procesos, nuevo_proceso);
    pthread_mutex_unlock(&mutex_procesos);

    if (repetido) {
        log_error(logger, "## PID: %d - Ya existe un proceso con ese PID", pid);
        list_destroy(nuevo_proceso->segmentos);
        list_destroy(nuevo_proceso->segmentos_suspendidos);
        free(nuevo_proceso->path);
        free(nuevo_proceso);
        return -1;
    }

    log_info(logger, "## PID: %d - Proceso Creado", pid);
    return 0;
}

// Mueve todos los segmentos activos al inicio de la memoria fisica, sin huecos entre ellos.
// Actualiza las bases en las tablas de segmentos de todos los procesos.
// Al terminar, lista_huecos queda como un unico hueco al final.
static void compactar_segmentos(void) {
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

void compactar_memoria(void) {
    pthread_mutex_lock(&mutex_procesos);
    compactar_segmentos();
    pthread_mutex_unlock(&mutex_procesos);
}

static bool tiene_segmento(t_proceso_km* proceso, int id_seg) {
    for (int i = 0; i < list_size(proceso->segmentos); i++) {
        if (((t_segmento*) list_get(proceso->segmentos, i))->id_segmento == id_seg) return true;
    }
    for (int i = 0; i < list_size(proceso->segmentos_suspendidos); i++) {
        if (((t_segmento_suspendido*) list_get(proceso->segmentos_suspendidos, i))->id_segmento == id_seg) return true;
    }
    return false;
}

// Devuelve 0 si se creo, -1 si el pedido es invalido, -2 si hay espacio pero fragmentado
// y -3 si no hay memoria suficiente en todo el sistema (ni compactando entra).
static int crear_segmento_sin_mutex(int pid, int id_seg, uint32_t tamano) {
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso == NULL) {
        log_error(logger, "crear_segmento: PID: %d no encontrado", pid);
        return -1;
    }
    if (tamano == 0 || tamano > (uint32_t) segment_max_size) {
        log_error(logger, "crear_segmento: PID: %d - tamano %u invalido (SEGMENT_MAX_SIZE es %d)",
                  pid, tamano, segment_max_size);
        return -1;
    }
    // El id forma parte de la direccion logica (id * SEGMENT_MAX_SIZE): tiene que entrar en
    // 32 bits y no repetirse, porque el segundo segmento seria inalcanzable.
    if (id_seg < 0 || (uint32_t) id_seg > UINT32_MAX / segment_max_size || tiene_segmento(proceso, id_seg) ||
        list_size(proceso->segmentos) + list_size(proceso->segmentos_suspendidos) >= MAX_SEGMENTOS) {
        log_error(logger, "crear_segmento: PID: %d - el segmento %d es invalido o ya existe", pid, id_seg);
        return -1;
    }

    t_hueco* hueco = encontrar_hueco(tamano);
    if (hueco == NULL) return espacio_libre_total() >= tamano ? -2 : -3;

    t_segmento* nuevo_segmento = malloc(sizeof(t_segmento));
    nuevo_segmento->id_segmento = id_seg;
    nuevo_segmento->base        = ocupar_hueco(hueco, tamano);
    nuevo_segmento->limite      = tamano;
    list_add(proceso->segmentos, nuevo_segmento);

    log_info(logger, "## PID: %d - Segmento Creado %d - Tamaño: %d", pid, id_seg, tamano);
    return 0;
}

int crear_segmento(int pid, int id_seg, uint32_t tamano) {
    pthread_mutex_lock(&mutex_procesos);
    int resultado = crear_segmento_sin_mutex(pid, id_seg, tamano);
    pthread_mutex_unlock(&mutex_procesos);
    return resultado;
}

// Registra el segmento que no se pudo crear por falta de memoria como "pendiente":
// una entrada mas en segmentos_suspendidos, igual que un segmento real movido a SWAP,
// pero sin bloques que restaurar (nunca llego a existir en ningun lado). De este modo
// desuspender_proceso() lo crea con la misma logica de siempre en cuanto haya hueco,
// sin necesitar codigo aparte.
void registrar_segmento_pendiente(int pid, int id_seg, uint32_t tamano) {
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso == NULL) {
        log_error(logger, "registrar_segmento_pendiente: PID: %d no encontrado", pid);
        return;
    }

    t_segmento_suspendido* pendiente = malloc(sizeof(t_segmento_suspendido));
    pendiente->id_segmento = id_seg;
    pendiente->tamanio     = tamano;
    pendiente->bloques_swap = list_create();

    pthread_mutex_lock(&mutex_procesos);
    list_add(proceso->segmentos_suspendidos, pendiente);
    pthread_mutex_unlock(&mutex_procesos);
}

static int posicion_de_segmento(t_proceso_km* proceso, int id_seg) {
    for (int i = 0; i < list_size(proceso->segmentos); i++) {
        if (((t_segmento*) list_get(proceso->segmentos, i))->id_segmento == id_seg) return i;
    }
    return -1;
}

void eliminar_segmento(int pid, int id_seg) {
    t_proceso_km* proceso = buscar_proceso(pid);
    int posicion = proceso == NULL ? -1 : posicion_de_segmento(proceso, id_seg);
    if (posicion == -1) {
        log_error(logger, "eliminar_segmento: No se encontro el segmento %d en el PID: %d", id_seg, pid);
        return;
    }

    pthread_mutex_lock(&mutex_procesos);
    t_segmento* segmento = list_remove(proceso->segmentos, posicion);
    liberar_espacio(segmento->base, segmento->limite);
    pthread_mutex_unlock(&mutex_procesos);

    log_info(logger, "## PID: %d - Segmento %d eliminado. Espacio liberado (Base: %d, Tamaño: %d)",
             pid, id_seg, segmento->base, segmento->limite);
    free(segmento);
}

static void destruir_suspendido(t_segmento_suspendido* suspendido) {
    while (!list_is_empty(suspendido->bloques_swap)) {
        int* nro_bloque = list_remove(suspendido->bloques_swap, 0);
        liberar_bloque_swap(*nro_bloque);
        free(nro_bloque);
    }
    list_destroy(suspendido->bloques_swap);
    free(suspendido);
}

void finalizar_proceso(int pid) {
    pthread_mutex_lock(&mutex_procesos);
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso != NULL) {
        list_remove_element(lista_procesos, proceso);
        while (!list_is_empty(proceso->segmentos)) {
            t_segmento* seg = list_remove(proceso->segmentos, 0);
            liberar_espacio(seg->base, seg->limite);
            free(seg);
        }
        while (!list_is_empty(proceso->segmentos_suspendidos)) {
            destruir_suspendido(list_remove(proceso->segmentos_suspendidos, 0));
        }
    }
    pthread_mutex_unlock(&mutex_procesos);

    if (proceso == NULL) {
        log_error(logger, "finalizar_proceso: No se encontro el proceso con PID: %d", pid);
        return;
    }
    list_destroy(proceso->segmentos);
    list_destroy(proceso->segmentos_suspendidos);
    free(proceso->path);
    free(proceso);

    log_info(logger, "## PID: %d - Proceso Finalizado y estructuras liberadas", pid);
}

// Devuelve el renglon numero `pc` del script, o NULL si el proceso no existe o el script
// es mas corto.
char* obtener_instruccion(int pid, uint32_t pc) {
    pthread_mutex_lock(&mutex_procesos);
    t_proceso_km* proceso = buscar_proceso(pid);
    char* path = proceso == NULL ? NULL : string_duplicate(proceso->path);
    pthread_mutex_unlock(&mutex_procesos);

    if (path == NULL) {
        log_error(logger, "obtener_instruccion: No se encontro el PID: %d", pid);
        return NULL;
    }

    FILE* archivo = fopen(path, "r");
    if (archivo == NULL) {
        log_error(logger, "No se pudo abrir el archivo de pseudocodigo: %s (%s)", path, strerror(errno));
        free(path);
        return NULL;
    }
    free(path);

    char* linea = NULL;
    size_t capacidad = 0;
    uint32_t linea_actual = 0;
    bool encontrada = false;
    while (!encontrada && getline(&linea, &capacidad, archivo) != -1) {
        encontrada = linea_actual == pc;
        linea_actual++;
    }
    fclose(archivo);

    usleep(instruction_delay * 1000); 

    if (!encontrada) {
        free(linea);
        return NULL;
    }
    linea[strcspn(linea, "\r\n")] = '\0';
    return linea;
}

// Estas tres se llaman con mutex_procesos tomado.
void inicializar_bloques_swap() {
    int total_bloques = swap_total_size / block_size_swap;
    for (int i = 0; i < total_bloques; i++) liberar_bloque_swap(i);
    log_info(logger, "SWAP inicializado: %d bloques de %d bytes disponibles", total_bloques, block_size_swap);
}

int obtener_bloque_libre() {
    if (list_is_empty(lista_bloques_swap_libres)) return -1;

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

// Reserva los bloques que ocupa un segmento. Devuelve NULL, sin reservar nada, si no alcanzan.
static t_segmento_suspendido* reservar_suspendido(t_segmento* segmento) {
    pthread_mutex_lock(&mutex_procesos);
    uint32_t bloques = block_size_swap == 0 ? 0 : (segmento->limite + block_size_swap - 1) / block_size_swap;
    if (block_size_swap == 0 || bloques > (uint32_t) list_size(lista_bloques_swap_libres)) {
        pthread_mutex_unlock(&mutex_procesos);
        return NULL;
    }

    t_segmento_suspendido* suspendido = malloc(sizeof(t_segmento_suspendido));
    suspendido->id_segmento  = segmento->id_segmento;
    suspendido->tamanio      = segmento->limite;
    suspendido->bloques_swap = list_create();
    for (uint32_t i = 0; i < bloques; i++) {
        int* numero_bloque = malloc(sizeof(int));
        *numero_bloque = obtener_bloque_libre();
        list_add(suspendido->bloques_swap, numero_bloque);
    }
    pthread_mutex_unlock(&mutex_procesos);
    return suspendido;
}

static bool copiar_a_swap(int pid, t_segmento* segmento, t_segmento_suspendido* suspendido) {
    char* bloque = malloc(block_size_swap);
    uint32_t movidos = 0;
    bool salio_bien = true;

    for (int i = 0; salio_bien && i < list_size(suspendido->bloques_swap); i++) {
        uint32_t a_mover = minimo_entre(segmento->limite - movidos, (uint32_t)block_size_swap);
        void* datos = leer_de_memoria(segmento->base + movidos, a_mover);
        salio_bien = datos != NULL;
        if (salio_bien) {
            memset(bloque, 0, block_size_swap);
            memcpy(bloque, datos, a_mover);
            salio_bien = escribir_bloque_swap(pid, *(int*) list_get(suspendido->bloques_swap, i), bloque);
        }
        free(datos);
        movidos += a_mover;
    }
    free(bloque);
    return salio_bien;
}

static bool copiar_desde_swap(int pid, t_segmento_suspendido* suspendido, uint32_t base) {
    char* bloque = malloc(block_size_swap + 1);
    uint32_t restaurados = 0;
    bool salio_bien = true;

    for (int i = 0; salio_bien && i < list_size(suspendido->bloques_swap); i++) {
        uint32_t a_escribir = minimo_entre(suspendido->tamanio - restaurados, (uint32_t)block_size_swap);
        salio_bien = leer_bloque_swap(pid, *(int*) list_get(suspendido->bloques_swap, i), bloque) &&
                     escribir_en_memoria(base + restaurados, bloque, a_escribir);
        restaurados += a_escribir;
    }
    free(bloque);
    return salio_bien;
}

// Mueve los segmentos del proceso a SWAP. Cada uno se libera de memoria recien cuando la
// copia termino bien: si falta SWAP o se cae, ese segmento queda donde estaba y no se
// pierde nada. Devuelve false si no pudo mover todos.
bool suspender_proceso(int pid) {
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso == NULL) {
        log_error(logger, "No se encontro el proceso %d para suspender", pid);
        return false;
    }

    while (!list_is_empty(proceso->segmentos)) {
        t_segmento* segmento = list_get(proceso->segmentos, 0);
        t_segmento_suspendido* suspendido = reservar_suspendido(segmento);
        bool copiado = suspendido != NULL && copiar_a_swap(pid, segmento, suspendido);

        pthread_mutex_lock(&mutex_procesos);
        if (copiado) {
            list_remove(proceso->segmentos, 0);
            list_add(proceso->segmentos_suspendidos, suspendido);
            liberar_espacio(segmento->base, segmento->limite);
        } else if (suspendido != NULL) {
            destruir_suspendido(suspendido);
        }
        pthread_mutex_unlock(&mutex_procesos);

        if (!copiado) {
            log_error(logger, "## PID: %d - No se pudo mover el segmento %d a SWAP, queda en memoria",
                      pid, segmento->id_segmento);
            return false;
        }
        free(segmento);
    }

    log_info(logger, "## PID: %d - Proceso suspendido", pid);
    return true;
}

// Reserva lugar en memoria para un segmento suspendido. Devuelve 0, -1 si no hay lugar o
// -2 si hay pero fragmentado (el llamador compacta y reintenta).
static int reservar_memoria(uint32_t tamanio, uint32_t* base) {
    pthread_mutex_lock(&mutex_procesos);
    int resultado = 0;
    t_hueco* hueco = encontrar_hueco(tamanio);
    if (hueco != NULL) {
        *base = ocupar_hueco(hueco, tamanio);
    } else {
        resultado = espacio_libre_total() >= tamanio ? -2 : -1;
    }
    pthread_mutex_unlock(&mutex_procesos);
    return resultado;
}

int desuspender_proceso(int pid) {
    t_proceso_km* proceso = buscar_proceso(pid);
    if (proceso == NULL) {
        log_error(logger, "No se encontro el proceso %d para des-suspender", pid);
        return -1;
    }

    while (!list_is_empty(proceso->segmentos_suspendidos)) {
        t_segmento_suspendido* suspendido = list_get(proceso->segmentos_suspendidos, 0);
        uint32_t base;
        int resultado = reservar_memoria(suspendido->tamanio, &base);
        if (resultado != 0) {
            if (resultado == -1) {
                log_warning(logger, "No hay espacio para des-suspender el segmento %d del PID: %d, se deja suspendido",
                            suspendido->id_segmento, pid);
            }
            return resultado;
        }

        bool copiado = copiar_desde_swap(pid, suspendido, base);

        pthread_mutex_lock(&mutex_procesos);
        if (copiado) {
            t_segmento* segmento = malloc(sizeof(t_segmento));
            segmento->id_segmento = suspendido->id_segmento;
            segmento->base        = base;
            segmento->limite      = suspendido->tamanio;
            list_add(proceso->segmentos, segmento);
            list_remove(proceso->segmentos_suspendidos, 0);
            destruir_suspendido(suspendido);
        } else {
            liberar_espacio(base, suspendido->tamanio);
        }
        pthread_mutex_unlock(&mutex_procesos);

        if (!copiado) {
            log_error(logger, "## PID: %d - No se pudo traer un segmento de SWAP", pid);
            return -1;
        }
    }

    log_info(logger, "## PID: %d - Proceso des-suspendido", pid);
    return 0;
}
