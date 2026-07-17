#include <utils/hello.h>
#include "kernel_memory.h"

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
int compaction_delay;

// Lista de Memory Sticks conectados (cada uno representa una franja del espacio físico)
t_list* memory_sticks;
uint32_t memoria_total = 0;
pthread_mutex_t mutex_ms = PTHREAD_MUTEX_INITIALIZER;

// Socket del Kernel Scheduler (para enviarle notificaciones sobre la memoria)
int socket_scheduler = -1;

// Socket del modulo SWAP y sus parametros (informados al conectarse)
int socket_swap = -1;
int block_size_swap = 0;
int swap_total_size = 0;
t_list* lista_bloques_swap_libres;
bool bloques_swap_inicializados = false;

int main(int argc, char* argv[]) {
    saludar("kernel_memory");
    obtener_config();

    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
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

void obtener_config() {
    config = config_create("kernel_memory.config");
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
}



// Atiende las operaciones que el Kernel Scheduler envía a KM.
static void manejar_kernel_scheduler(int socket) {
    socket_scheduler = socket;
    log_info(logger, "## Kernel Scheduler conectado");

    int cod_op;
    while ((cod_op = recibir_operacion(socket)) != -1) {
        switch (cod_op) {
            case INICIAR_PROCESO: {
                t_list* datos = recibir_paquete(socket);
                uint32_t* pid = list_get(datos, 0);
                char*    path = list_get(datos, 1);
                crear_proceso((int)*pid, path);
                list_destroy_and_destroy_elements(datos, free);
                break;
            }
            case SUSPENDER_PROCESO: {
                int pid;
                recv(socket, &pid, sizeof(int), MSG_WAITALL);

                suspender_proceso(pid);

                int cod_resp = PROCESO_SUSPENDIDO;
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &pid, sizeof(int), 0);
                break;
            }
            case DESSUSPENDER_PROCESO: {
                int pid;
                recv(socket, &pid, sizeof(int), MSG_WAITALL);

                desuspender_proceso(pid);

                int cod_resp = PROCESO_DESSUSPENDIDO;
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &pid, sizeof(int), 0);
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
                    // Hay memoria libre pero dispersa: necesitamos compactar.
                    // Avisamos al scheduler, esperamos que desaloje todas las CPUs,
                    // compactamos, y avisamos que terminamos. Todo en línea.
                    log_info(logger, "## PID:%d Seg:%d - Sin hueco contiguo. Solicitando compactacion.", pid, id_seg);

                    int cod_inicio = INICIAR_COMPACTACION;
                    send(socket, &cod_inicio, sizeof(int), 0);

                    // Bloqueamos hasta que el scheduler confirme que desalojó todas las CPUs
                    int confirmacion;
                    recv(socket, &confirmacion, sizeof(int), MSG_WAITALL);

                    compactar_memoria();

                    int cod_fin = FIN_COMPACTACION;
                    send(socket, &cod_fin, sizeof(int), 0);

                    // Reintentamos crear el segmento ahora que la memoria está compactada
                    resultado = crear_segmento((int)pid, id_seg, tam);
                    log_info(logger, "## Compactacion completa. Resultado de creacion de segmento: %d", resultado);
                }

                int cod_resp = SEGMENTO_CREADO;
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &resultado, sizeof(int), 0);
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
                send(socket, &cod_resp, sizeof(int), 0);
                send(socket, &resultado, sizeof(int), 0);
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
            case PEDIR_INSTRUCCIONES: {
                t_list* datos_instr = recibir_paquete(socket);
                int pid      = *(int*)      list_get(datos_instr, 0);
                uint32_t pc  = *(uint32_t*) list_get(datos_instr, 1);
                list_destroy_and_destroy_elements(datos_instr, free);

                char* instruccion = obtener_instruccion(pid, pc);

                int dummy_op = PEDIR_INSTRUCCIONES;
                send(socket, &dummy_op, sizeof(int), 0);

                if (instruccion != NULL) {
                    log_info(logger, "## PID: %d - Obtener instruccion: %d Instruccion: %s", pid, pc, instruccion);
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
                    log_error(logger, "PEDIR_CONTEXTO: No se encontro el PID %d", pid_pedido);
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
                    log_debug(logger, "Contexto actualizado para PID %d", pid_guardar);
                } else {
                    log_error(logger, "GUARDAR_CONTEXTO: No se encontro el PID %d", pid_guardar);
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
    pthread_mutex_unlock(&mutex_ms);

    log_info(logger, "## Memory Stick de %d bytes conectado en %s:%s (dir. %d - %d)",
             memStick->tamanio, memStick->ip, memStick->puerto,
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
    memset(nuevo_proceso, 0, sizeof(t_proceso_km));
    nuevo_proceso->pid = pid;
    nuevo_proceso->path = string_duplicate(path);
    nuevo_proceso->segmentos = list_create();
    nuevo_proceso->segmentos_suspendidos = list_create();

    list_add(lista_procesos, nuevo_proceso);
    
    log_info(logger, "## PID: %d - Proceso Creado", pid);
    return 0; 
}

// Devuelve true si el segmento A empieza antes que el B en memoria.
// Lo usa list_sort para ordenar segmentos de menor a mayor base.
static bool comparar_por_base(void* a, void* b) {
    return ((t_segmento*)a)->base < ((t_segmento*)b)->base;
}

// Mueve todos los segmentos activos al principio de la memoria física,
// eliminando los huecos que hay entre ellos.
// Al terminar queda un único hueco grande al final.
void compactar_memoria() {
    log_info(logger, "## Iniciando compactacion de memoria");

    // --- Paso 1: juntamos todos los segmentos de todos los procesos ---
    // Creamos una lista temporal con punteros a los segmentos (no los copiamos).
    t_list* segmentos_a_mover = list_create();
    for (int i = 0; i < list_size(lista_procesos); i++) {
        t_proceso_km* proceso_actual = list_get(lista_procesos, i);
        for (int j = 0; j < list_size(proceso_actual->segmentos); j++) {
            list_add(segmentos_a_mover, list_get(proceso_actual->segmentos, j));
        }
    }

    // --- Paso 2: los ordenamos por dirección base, de menor a mayor ---
    list_sort(segmentos_a_mover, comparar_por_base);

    // --- Paso 3: movemos cada segmento hacia el principio ---
    uint32_t siguiente_base_libre = 0;

    for (int i = 0; i < list_size(segmentos_a_mover); i++) {
        t_segmento* segmento_actual = list_get(segmentos_a_mover, i);

        if (segmento_actual->base != siguiente_base_libre) {
            // Leemos los bytes del segmento desde su posición actual en el Memory Stick
            void* datos = leer_de_memoria(segmento_actual->base, segmento_actual->limite);
            // Los escribimos en la nueva posición (más cerca del principio)
            escribir_en_memoria(siguiente_base_libre, datos, segmento_actual->limite);
            free(datos);

            log_info(logger, "## Compactacion: segmento %d movido de %u a %u (tam=%u)",
                     segmento_actual->id_segmento, segmento_actual->base, siguiente_base_libre, segmento_actual->limite);

            // Actualizamos la base en la estructura del proceso.
            // Cuando la CPU pida el contexto, recibirá la dirección nueva.
            segmento_actual->base = siguiente_base_libre;
        }

        siguiente_base_libre += segmento_actual->limite;
    }

    // La lista temporal ya no se necesita.
    // Usamos list_destroy (sin destroy_elements) porque los segmentos siguen vivos
    // dentro de sus procesos — solo queríamos un listado auxiliar para ordenar.
    list_destroy(segmentos_a_mover);

    // --- Paso 4: reconstruimos lista_huecos con un único hueco al final ---
    list_destroy_and_destroy_elements(lista_huecos, free);
    lista_huecos = list_create();

    if (siguiente_base_libre < memoria_total) {
        t_hueco* hueco_final = malloc(sizeof(t_hueco));
        hueco_final->base   = siguiente_base_libre;
        hueco_final->limite = memoria_total - siguiente_base_libre;
        list_add(lista_huecos, hueco_final);
        log_info(logger, "## Compactacion terminada. Hueco libre: base=%u tamaño=%u",
                 hueco_final->base, hueco_final->limite);
    } else {
        log_info(logger, "## Compactacion terminada. Memoria completamente ocupada.");
    }

    // --- Paso 5: esperamos el delay configurado (en milisegundos → microsegundos) ---
    usleep((useconds_t)compaction_delay * 1000);
}

int crear_segmento(int pid, int id_seg, uint32_t tamano) {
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
            log_error(logger, "crear_segmento: PID %d no encontrado", pid);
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

        log_info(logger, "## PID: %d - Segmento %d creado en base %d, tamaño %d", pid, id_seg, nuevo_segmento->base, tamano);
        return 0;
    } else {
        // No hay hueco contiguo. Calculamos cuanta memoria libre hay en total.
        uint32_t libre_total = 0;
        for (int i = 0; i < list_size(lista_huecos); i++) {
            t_hueco* hueco_actual = list_get(lista_huecos, i);
            libre_total += hueco_actual->limite;
        }
        if (libre_total >= tamano) {
            // Hay suficiente memoria libre pero dispersa: compactar ayudaría
            return -2;
        } else {
            // Ni compactando habría espacio suficiente
            return -1;
        }
    }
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
        log_error(logger, "eliminar_segmento: No se encontro el proceso con PID %d", pid);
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
        log_error(logger, "eliminar_segmento: No se encontro el segmento %d en el PID %d", id_seg, pid);
        return;
    }

    list_remove(proceso->segmentos, index_segmento);

    t_hueco* nuevo_hueco = malloc(sizeof(t_hueco));
    nuevo_hueco->base = segmento_a_eliminar->base;
    nuevo_hueco->limite = segmento_a_eliminar->limite;

    list_add(lista_huecos, nuevo_hueco);

    free(segmento_a_eliminar);

    log_info(logger, "PID: %d - Segmento %d eliminado. Espacio liberado (Base: %d, Tamaño: %d)",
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
        log_error(logger, "finalizar_proceso: No se encontro el proceso con PID %d", pid);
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
        log_error(logger, "obtener_instruccion: No se encontro el PID %d", pid);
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
        log_error(logger, "No se pudo abrir el archivo de pseudocodigo: %s", path_completo);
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

    log_info(logger, "## PID: %d - Proceso suspendido", pid);
}

void desuspender_proceso(int pid) {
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
        return;
    }

    while (!list_is_empty(proceso->segmentos_suspendidos)) {
        t_segmento_suspendido* suspendido = list_get(proceso->segmentos_suspendidos, 0);

        t_hueco* hueco = encontrar_hueco(suspendido->tamanio);
        if (hueco == NULL) {
            log_warning(logger, "No hay espacio para des-suspender el segmento %d del PID %d, se deja suspendido",
                        suspendido->id_segmento, pid);
            break;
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
}