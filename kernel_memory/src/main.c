#include <utils/hello.h>
#include "kernel_memory.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* puerto_escucha;
sem_t sem_cpus_libres;
t_list* lista_procesos;
t_list* lista_huecos;
char* allocation_strategy;char* ruta_scripts;   // directorio donde viven los archivos de pseudocódigo (.txt)
int instruction_delay;

t_list* procesos;
pthread_mutex_t mutex_procesos = PTHREAD_MUTEX_INITIALIZER;

// Lista de Memory Sticks conectados (cada uno representa una franja del espacio físico)
t_list* memory_sticks;
uint32_t memoria_total = 0;
pthread_mutex_t mutex_ms = PTHREAD_MUTEX_INITIALIZER;

// Socket del Kernel Scheduler (para enviarle notificaciones sobre la memoria)
int socket_scheduler = -1;

int main(int argc, char* argv[]) {
    saludar("kernel_memory");
    obtener_config();

    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
    }

    procesos      = list_create();
    memory_sticks = list_create();

    // cpus_conectadas es global de utils, la inicializamos para evitar punteros nulos
    cpus_conectadas = list_create();
    sem_init(&sem_cpus_libres, 0, 0);

    
    lista_procesos = list_create();
    lista_huecos = list_create();
    // TODO: Acá faltaría agregar el primer t_hueco gigante cuando integren Memory Stick

    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return 1;
    }
    


    cpus_conectadas = list_create();
    sem_init(&sem_cpus_libres, 0, 0);

    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
    aceptar_clientes_km(socket_servidor);

    return 0;
}

void obtener_config() {
    config = config_create("src/kernel_memory.config");
    if (!config) {
        printf("Error al cargar la configuracion\n");
        exit(1);
    }
    puerto_escucha    = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level         = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
    ruta_scripts      = config_get_string_value(config, "SCRIPTS_BASEPATH");
    instruction_delay = config_get_int_value(config, "INSTRUCTION_DELAY");
}



// Atiende las operaciones que el Kernel Scheduler envía a KM.
static void manejar_kernel_scheduler(int socket) {
    socket_scheduler = socket;
    log_info(logger, "## Kernel Scheduler conectado");

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        switch (cod_op) {
            case INICIAR_PROCESO: {
                // TODO Issue 3: crear t_proceso_km con pid y path
                t_list* datos = recibir_paquete(socket);
                uint32_t* pid = list_get(datos, 0);
                char*    path = list_get(datos, 1);
                log_info(logger, "INICIAR_PROCESO PID %d path '%s' (TODO Issue 3)", *pid, path);
                list_destroy_and_destroy_elements(datos, free);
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
    log_info(logger, "## CPU %d conectada", cpu_id);

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        switch (cod_op) {
            case PEDIR_INSTRUCCIONES: {}
                // Issue 3: leer línea `pc` del archivo de pseudocódigo y devolverla
            case PEDIR_CONTEXTO: {}
                //  Issue 3: retornar tabla de segmentos + registros del proceso
            case GUARDAR_CONTEXTO: {}
                // Issue 3: actualizar registros del proceso con los que envió la CPU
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
            break;
        case KS: {
            int ok = 1;
            send(args->socket, &ok, sizeof(int), 0);
            manejar_kernel_scheduler(args->socket);
            break;
        }
        case CPU: {
            int ok = 1;
            send(args->socket, &ok, sizeof(int), 0);
            manejar_cpu_km(args->socket, args->id);
            break;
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
        recv(memStick->socket, resultado + leidos, a_leer, MSG_WAITALL);

        pthread_mutex_unlock(&memStick->mutex);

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
        recv(memStick->socket, &ok, sizeof(int), MSG_WAITALL);

        pthread_mutex_unlock(&memStick->mutex);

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

    pthread_mutex_lock(&mutex_ms);
    memStick->dir_inicio = memoria_total; //le digo "vos arrancas cndo termina el ultimo mstick"
    memoria_total       += memStick->tamanio; // recalculo el final de la lista
    list_add(memory_sticks, memStick); // y lo agrego a mi indice
    pthread_mutex_unlock(&mutex_ms);

    log_info(logger, "## Memory Stick de %d bytes conectado (dir. %d - %d)",
             memStick->tamanio,
             memStick->dir_inicio,
             memStick->dir_inicio + memStick->tamanio - 1);

    // Confirmar al Memory Stick que quedo registrado
    int ok = 1;
    send(socket, &ok, sizeof(int), 0);

    // Notificar al scheduler: "ojo q hay más memoria disponible
    if (socket_scheduler != -1) {
        int cod_op = NUEVA_MEMORIA_DISPONIBLE;
        send(socket_scheduler, &cod_op, sizeof(int), 0);
    }

    // Esperar desconexión. 
    // El memStick no envía datos posta a KM, pero esto deja el hilo bloquedo, con espera activa hasta que pase una de 2 cosas:
    // Mientras recv vaya devolviendo >0 (llegaron bytes, MS sigue conectado), lo dejo bloqueado y me mantengo en el loop
    // Solo salgo cuando devuelva 0 (se apago el socket del ms) o -1 (error). Ambos casos representan corrupcion en memoria
    int varDescartable;
    while (recv(socket, &varDescartable, sizeof(int), MSG_WAITALL) > 0) {}

    // Si llegamos acá, el Memory Stick se cayó → corrupción de memoria
    log_error(logger, "## Memory Stick (dir. inicio %d) desconectado: CORRUPCION DE MEMORIA",
              memStick->dir_inicio);

    pthread_mutex_lock(&mutex_ms); //lo saco d la lista
    for (int i = 0; i < list_size(memory_sticks); i++) {
        if (list_get(memory_sticks, i) == memStick) {
            list_remove(memory_sticks, i);
            break;
        }
    }
    memoria_total -= memStick->tamanio;// lo saco de la cant d memoria disponible q tengo
    pthread_mutex_unlock(&mutex_ms);

    pthread_mutex_destroy(&memStick->mutex); 
    free(memStick); // y lo aniquilo

    if (socket_scheduler != -1) {
        int cod_op = CORRUPCION_MEMORIA;
        send(socket_scheduler, &cod_op, sizeof(int), 0);
    }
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

    allocation_strategy = config_get_string_value(config, "ALLOCATION_STRATEGY");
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
    t_proceso_km* nuevo_proceso = malloc(sizeof(t_proceso_km));
    nuevo_proceso->pid = pid;
    nuevo_proceso->path = string_duplicate(path); 
    nuevo_proceso->segmentos = list_create();
    
    list_add(lista_procesos, nuevo_proceso);
    
    log_info(logger, "## PID: %d - Proceso Creado", pid);
    return 0; 
}

int crear_segmento(int pid, int id_seg, uint32_t tamano) {
    t_hueco* hueco = encontrar_hueco(tamano);

    if (hueco != NULL) {
        t_segmento* nuevo_segmento = malloc(sizeof(t_segmento));
        nuevo_segmento->id_segmento = id_seg;
        nuevo_segmento->base = hueco->base;
        nuevo_segmento->limite = tamano;

        hueco->base += tamano;
        hueco->limite -= tamano;
        
        if(hueco->limite == 0) {
            // Remover hueco vacío de la lista
        }

        log_info(logger, "## PID: %d - Segmento Creado %d Tamaño: %d", pid, id_seg, tamano);
        return 0; 
    } else {
        // Lógica de compactación o error por falta de espacio 
        return -1; 
    }
}

void eliminar_segmento(int pid, int id_seg) {
    // Implementación futura
}

void finalizar_proceso(int pid) {
    // Implementación futura
}