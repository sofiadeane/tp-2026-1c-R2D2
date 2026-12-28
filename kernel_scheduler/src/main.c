#include <scheduler.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
#include <semaphore.h>
#include <commons/string.h>
#include <time.h>
#include <errno.h>

// tanto sem_wait() como usleep() pueden retornar antes de lo esperado si al hilo le llega una señal
// mientras esperan (un EINTR). Si no se reintenta en ese caso, un hilo puede creer que ya paso el
// timeout completo cuando en realidad se lo interrumpieron a mitad de camino.
static void sem_wait_ei(sem_t* sem) {
    while (sem_wait(sem) == -1 && errno == EINTR) continue;
}

static void usleep_ei(useconds_t usec) {
    struct timespec ts;
    ts.tv_sec  = usec / 1000000;
    ts.tv_nsec = (usec % 1000000) * 1000;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) continue;
}

// ---------------- Configuracion ----------------

t_config* config;
t_log* logger;
t_log_level log_level;
char* puerto_escucha;
char* ip_kernel_memory;
char* puerto_kernel_memory;
char* algoritmo_planificacion;
int rr_quantum;
int suspension_timeout;
int num_colas;
char** queues_algorithms;
bool hay_desalojo_entre_colas;

// ---------------- Estado del planificador ----------------

// Un solo mutex protege TODO lo que sigue (procesos, CPUs, colas, mutex simulados y
// modulos de IO). Un cambio de estado toca varias de estas cosas a la vez: con un mutex
// para cada una, otro hilo podia ver el cambio por la mitad (por ejemplo, la CPU ya libre
// pero la respuesta anterior sin mandar).
//
// Reglas:
//  - Las funciones de este archivo se llaman con mutex_planificador tomado, salvo las que
//    dicen "SIN el mutex".
//  - Nunca se espera una respuesta de Kernel Memory con el mutex tomado: el hilo que lee
//    esa respuesta tambien lo necesita, y seria un deadlock.
//  - Todo cambio que pueda destrabar a otro hilo avisa por cond_planificador.
static pthread_mutex_t mutex_planificador = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cond_planificador  = PTHREAD_COND_INITIALIZER;

static t_list*  lista_todos_pcb;
static t_list*  cpus_conectadas;
static t_list** colas_ready;            // una por prioridad (una sola si no es CMN)
static t_list*  cola_susp_ready;
static t_list*  lista_mutexes;
static t_list*  lista_modulos_io;
static t_list*  lista_procesos_finalizados;
static uint32_t proximo_pid = 0;        // nunca se reutiliza: un aviso viejo no puede
                                        // confundirse con un proceso nuevo
static int  proximo_nro_ejecucion = 1;
static bool revisar_suspendidos   = false; // hay memoria nueva: despierta al mediano plazo
static bool compactando           = false; // KM esta compactando: no se ejecuta nada
static bool esperando_evacuacion  = false; // falta avisarle a KM que las CPUs pararon

static void tomar(void)   { pthread_mutex_lock(&mutex_planificador); }
static void soltar(void)  { pthread_mutex_unlock(&mutex_planificador); }
static void avisar(void)  { pthread_cond_broadcast(&cond_planificador); }
static void esperar(void) { pthread_cond_wait(&cond_planificador, &mutex_planificador); }

static void lanzar_hilo(void* (*funcion)(void*), void* arg) {
    pthread_t hilo;
    if (pthread_create(&hilo, NULL, funcion, arg) != 0) {
        log_error(logger, "No se pudo crear un hilo, no se puede seguir");
        exit(EXIT_FAILURE);
    }
    pthread_detach(hilo);
}

static void agregar_a_ready(t_pcb* pcb);
static void finalizar_proceso(t_pcb* pcb, const char* motivo);

// ---------------- Pedidos a Kernel Memory ----------------

// Un unico hilo (hilo_escucha_memoria) lee el socket de KM; el que hizo el pedido espera
// aca su respuesta. `turno` hace que haya un solo pedido por canal en vuelo, asi que la
// respuesta que llega siempre es la del que esta esperando.
//
// Hay dos canales porque crear un segmento y des-suspender pueden disparar una
// compactacion, que recien termina cuando las demas CPUs completan sus propios pedidos: si
// compartieran canal, esas CPUs quedarian esperando un turno que nunca se libera.
typedef struct {
    pthread_mutex_t turno;
    sem_t llego;
    int codigo;
    int valor;
    t_list* campos; // solo LEER_MEMORIA
} t_canal_km;

static t_canal_km canal_simple      = { .turno = PTHREAD_MUTEX_INITIALIZER };
static t_canal_km canal_compactable = { .turno = PTHREAD_MUTEX_INITIALIZER };

static int socket_kernel_memory;
static pthread_mutex_t mutex_envio_km = PTHREAD_MUTEX_INITIALIZER; // un mensaje por vez

static t_paquete* crear_pedido(op_code codigo, uint32_t pid) {
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = codigo;
    agregar_a_paquete(paquete, &pid, sizeof(uint32_t));
    return paquete;
}

static void agregar_numero(t_paquete* paquete, uint32_t numero) {
    agregar_a_paquete(paquete, &numero, sizeof(uint32_t));
}

static void enviar_a_km(t_paquete* paquete) {
    pthread_mutex_lock(&mutex_envio_km);
    enviar_paquete(paquete, socket_kernel_memory);
    pthread_mutex_unlock(&mutex_envio_km);
    eliminar_paquete(paquete);
}

// SIN el mutex. Manda el pedido y espera la respuesta.
static t_canal_km pedir_a_km(t_canal_km* canal, t_paquete* pedido) {
    pthread_mutex_lock(&canal->turno);
    enviar_a_km(pedido);
    sem_wait_ei(&canal->llego);
    t_canal_km respuesta = *canal;
    pthread_mutex_unlock(&canal->turno);
    return respuesta;
}

static void entregar_respuesta(t_canal_km* canal, int codigo, int valor, t_list* campos) {
    canal->codigo = codigo;
    canal->valor  = valor;
    canal->campos = campos;
    sem_post(&canal->llego);
}

// ---------------- Procesos ----------------

static const char* nombre_estado(t_estado estado) {
    const char* nombres[] = { "NEW", "READY", "EXEC", "BLOCK", "SUSP_READY", "SUSP_BLOCK", "EXIT" };
    return nombres[estado];
}

static void cambiar_estado(t_pcb* pcb, t_estado nuevo) {
    log_info(logger, "## (%d) Pasa del estado %s al estado %s", pcb->pid,
             nombre_estado(pcb->estado), nombre_estado(nuevo));
    pcb->estado = nuevo;
}

static t_pcb* buscar_pcb_por_pid(uint32_t pid) {
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        t_pcb* p = list_get(lista_todos_pcb, i);
        if (p->pid == pid) return p;
    }
    return NULL;
}

static void pedir_revision_de_suspendidos(void) {
    revisar_suspendidos = true;
    avisar();
}

// Registro de procesos finalizados (se imprime cada vez que termina uno)
static void registrar_fin_proceso(uint32_t pid, const char* motivo) {
    log_info(logger, "## (%d) finalizó su ejecución con motivo de %s", pid, motivo);
    list_add(lista_procesos_finalizados, string_from_format("[PID: %d] - Finalizado con motivo: %s", pid, motivo));

    int n = list_size(lista_procesos_finalizados);
    log_info(logger, "=== Procesos finalizados (total: %d ) ===", n);
    for (int i = 0; i < n; i++) {
        log_info(logger, "  [%d] %s", i + 1, (char*) list_get(lista_procesos_finalizados, i));
    }
    log_info(logger, "=======================================");
}

// ---------------- CPUs ----------------

static void enviar_interrupcion(t_cpu* cpu) {
    int mensaje[] = { INTERRUPCION, cpu->nro_ejecucion };
    enviar_todo(cpu->socket_interrupt, mensaje, sizeof(mensaje));
}

// Le avisa a KM que puede compactar, en cuanto ninguna CPU este usando la memoria.
static void confirmar_evacuacion_si_corresponde(void) {
    if (!esperando_evacuacion) return;
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        if (((t_cpu*) list_get(cpus_conectadas, i))->ejecutando) return;
    }

    esperando_evacuacion = false;
    int codigo = CPUS_DESALOJADAS;
    pthread_mutex_lock(&mutex_envio_km);
    enviar_todo(socket_kernel_memory, &codigo, sizeof(int));
    pthread_mutex_unlock(&mutex_envio_km);
}

static void marcar_cpu_detenida(t_cpu* cpu) {
    cpu->ejecutando = false;
    confirmar_evacuacion_si_corresponde();
}

// Le saca el proceso a la CPU, que queda lista para otro.
static t_pcb* liberar_cpu(t_cpu* cpu) {
    t_pcb* pcb = cpu->pcb;
    cpu->pcb   = NULL;
    cpu->libre = true;
    marcar_cpu_detenida(cpu);
    avisar();
    return pcb;
}

static void enviar_pcb_a_cpu(t_cpu* cpu) {
    cpu->ejecutando = true;
    t_paquete* paquete = crear_pedido(EJECUTAR_PROCESO, cpu->pcb->pid);
    agregar_numero(paquete, cpu->nro_ejecucion);
    enviar_paquete(paquete, cpu->socket);
    eliminar_paquete(paquete);
}

// El proceso sigue en la misma CPU despues de una syscall que no lo bloquea.
static void devolver_proceso_a_cpu(t_cpu* cpu) {
    while (compactando) esperar(); // sus segmentos se estan moviendo
    enviar_pcb_a_cpu(cpu);
}

// ---------------- Corto plazo ----------------

static bool es_cmn(void) {
    return strcmp(algoritmo_planificacion, "CMN") == 0;
}

// En FIFO y RR hay una sola cola: la prioridad se guarda pero no se usa.
static int nro_de_cola(int prioridad) {
    return es_cmn() ? prioridad : 0;
}

static bool prioridad_valida(int prioridad) {
    return !es_cmn() || (prioridad >= 0 && prioridad < num_colas);
}

static bool usa_quantum(t_pcb* pcb) {
    return strcmp(queues_algorithms[nro_de_cola(pcb->prioridad)], "RR") == 0;
}

// Si entro a READY un proceso mas prioritario que alguno en ejecucion y no hay CPUs para
// todos, interrumpe al menos prioritario.
static void desalojar_si_corresponde(t_pcb* nuevo) {
    if (!es_cmn() || !hay_desalojo_entre_colas) return;

    int cpus_libres = 0;
    int en_ready = 0;
    t_cpu* victima = NULL;
    for (int i = 0; i < num_colas; i++) en_ready += list_size(colas_ready[i]);
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->libre) cpus_libres++;
        if (cpu->pcb == NULL || cpu->pcb->motivo_desalojo != DESALOJO_POR_QUANTUM) continue;
        if (cpu->pcb->prioridad <= nuevo->prioridad) continue;
        if (victima == NULL || cpu->pcb->prioridad > victima->pcb->prioridad) victima = cpu;
    }
    if (victima == NULL || cpus_libres >= en_ready) return;

    log_info(logger, "## (%d) Prioridad: %d - Desalojado por cola más prioritaria por el proceso %d con prioridad %d",
             victima->pcb->pid, victima->pcb->prioridad, nuevo->pid, nuevo->prioridad);
    victima->pcb->motivo_desalojo = DESALOJO_POR_PRIORIDAD;
    enviar_interrupcion(victima);
}

static void agregar_a_ready(t_pcb* pcb) {
    cambiar_estado(pcb, READY);
    list_add(colas_ready[nro_de_cola(pcb->prioridad)], pcb);
    desalojar_si_corresponde(pcb);
    avisar();
}

// Reencola al proceso desalojado por compactacion al FRENTE de su cola (no al final),
// para que retome apenas termine la compactacion en vez de esperar a los que ya estaban.
static void devolver_al_frente_de_ready(t_pcb* pcb) {
    cambiar_estado(pcb, READY);
    list_add_in_index(colas_ready[nro_de_cola(pcb->prioridad)], 0, pcb);
    avisar();
}

static t_pcb* sacar_proximo_de_ready(void) {
    for (int i = 0; i < num_colas; i++) {
        if (!list_is_empty(colas_ready[i])) return list_remove(colas_ready[i], 0);
    }
    return NULL;
}

static bool hay_procesos_en_ready(void) {
    for (int i = 0; i < num_colas; i++) {
        if (!list_is_empty(colas_ready[i])) return true;
    }
    return false;
}

static t_cpu* obtener_cpu_libre(void) {
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->libre) return cpu;
    }
    return NULL;
}

// SIN el mutex. Un hilo por turno: si al despertarse el turno ya termino, no hace nada.
static void* controlador_quantum(void* arg) {
    int nro_ejecucion = *(int*) arg;
    free(arg);
    usleep_ei(rr_quantum * 1000);

    tomar();
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->pcb != NULL && cpu->nro_ejecucion == nro_ejecucion) enviar_interrupcion(cpu);
    }
    soltar();
    return NULL;
}

// SIN el mutex
static void* hilo_planificador_corto_plazo(void* arg) {
    (void) arg;
    tomar();
    while (1) {
        t_cpu* cpu;
        while (compactando || !hay_procesos_en_ready() || (cpu = obtener_cpu_libre()) == NULL) esperar();

        cpu->pcb           = sacar_proximo_de_ready();
        cpu->libre         = false;
        cpu->nro_ejecucion = proximo_nro_ejecucion++;
        cpu->pcb->motivo_desalojo = DESALOJO_POR_QUANTUM;
        cambiar_estado(cpu->pcb, EXEC);
        enviar_pcb_a_cpu(cpu);

        if (usa_quantum(cpu->pcb)) {
            int* nro = malloc(sizeof(int));
            *nro = cpu->nro_ejecucion;
            lanzar_hilo(controlador_quantum, nro);
        }
    }
    return NULL;
}

// La CPU devolvio el proceso porque la interrumpimos.
static void atender_interrupcion(t_cpu* cpu) {
    t_pcb* pcb = liberar_cpu(cpu);
    switch (pcb->motivo_desalojo) {
        case DESALOJO_POR_PRIORIDAD:
            log_info(logger, "## (%d) - Desalojado por prioridad", pcb->pid);
            agregar_a_ready(pcb);
            break;
        case DESALOJO_POR_COMPACTACION:
            log_info(logger, "## (%d) - Desalojado por compactacion, vuelve al frente de READY", pcb->pid);
            devolver_al_frente_de_ready(pcb);
            break;
        case DESALOJO_POR_QUANTUM:
            log_info(logger, "## (%d) - Desalojado por fin de quantum", pcb->pid);
            agregar_a_ready(pcb);
            break;
    }
}

// ---------------- Mutex simulados y herencia de prioridades ----------------

static t_mutex_simulado* buscar_mutex(const char* nombre) {
    for (int i = 0; i < list_size(lista_mutexes); i++) {
        t_mutex_simulado* m = list_get(lista_mutexes, i);
        if (strcmp(m->nombre, nombre) == 0) return m;
    }
    return NULL;
}

// La prioridad de un proceso es la mejor entre la propia y la de todos los que esperan
// algun mutex suyo. Se recalcula entera cada vez en lugar de guardar "la anterior", que
// falla cuando tiene mas de un mutex. Si a su vez esta esperando otro mutex, el cambio se
// propaga al dueño de ese.
static void recalcular_prioridad(t_pcb* pcb) {
    while (pcb != NULL) {
        int nueva = pcb->prioridad_base;
        for (int i = 0; i < list_size(lista_mutexes); i++) {
            t_mutex_simulado* m = list_get(lista_mutexes, i);
            if (m->owner != pcb) continue;
            for (int j = 0; j < list_size(m->bloqueados); j++) {
                t_pcb* bloqueado = list_get(m->bloqueados, j);
                if (bloqueado->prioridad < nueva) nueva = bloqueado->prioridad;
            }
        }
        if (nueva == pcb->prioridad) return;

        log_info(logger, "## %d Cambio de prioridad: %d - %d", pcb->pid, pcb->prioridad, nueva);
        bool en_ready = pcb->estado == READY &&
                        list_remove_element(colas_ready[nro_de_cola(pcb->prioridad)], pcb);
        pcb->prioridad = nueva;
        if (en_ready) {
            list_add(colas_ready[nro_de_cola(nueva)], pcb);
            desalojar_si_corresponde(pcb);
            avisar();
        }
        pcb = pcb->mutex_esperado == NULL ? NULL : pcb->mutex_esperado->owner;
    }
}

// Suelta el mutex y se lo da al primero que lo esperaba.
static void liberar_mutex(t_mutex_simulado* m) {
    t_pcb* anterior = m->owner;
    log_info(logger, "## (%d) Libera el Mutex %s", anterior->pid, m->nombre);

    t_pcb* siguiente = list_is_empty(m->bloqueados) ? NULL : list_remove(m->bloqueados, 0);
    m->owner = siguiente;
    if (anterior->estado != EXIT) recalcular_prioridad(anterior);
    if (siguiente != NULL) {
        siguiente->mutex_esperado = NULL;
        recalcular_prioridad(siguiente);
        agregar_a_ready(siguiente);
    }
}

static void responder_a_cpu(t_cpu* cpu, int sigue) {
    enviar_todo(cpu->socket, &sigue, sizeof(int));
}

// un proceso quiere tomar el mutex
// si está libre: lo toma y sigue en EXEC → le respondemos OK a la CPU
// si está ocupado: pasa a BLOCK y se encola en la cola del mutex
// La respuesta se manda ANTES de liberar la CPU: si no, podria leer como respuesta el
// siguiente proceso que se le asigna.
static void manejar_mutex_lock(t_cpu* cpu, char* nombre) {
    t_pcb* pcb = cpu->pcb;
    t_mutex_simulado* m = buscar_mutex(nombre);

    if (m == NULL) {
        log_error(logger, "(%d) MUTEX_LOCK: mutex '%s' no existe (falta MUTEX_CREATE)", pcb->pid, nombre);
        responder_a_cpu(cpu, 0);
        finalizar_proceso(liberar_cpu(cpu), "MUTEX_INEXISTENTE");
    } else if (m->owner == NULL) {
        m->owner = pcb;
        log_info(logger, "## (%d) Toma el Mutex %s", pcb->pid, nombre);
        responder_a_cpu(cpu, 1);
    } else {
        log_info(logger, "(%d) MUTEX_LOCK '%s': ocupado por (%d), proceso pasa a BLOCK",
                 pcb->pid, nombre, m->owner->pid);
        responder_a_cpu(cpu, 0);
        liberar_cpu(cpu);
        cambiar_estado(pcb, BLOCK);
        pcb->generacion_bloqueo++; // no es un bloqueo de IO: invalida cualquier monitor de suspension viejo
        pcb->mutex_esperado = m;
        list_add(m->bloqueados, pcb);
        recalcular_prioridad(m->owner);
    }
}

static void manejar_mutex_unlock(t_cpu* cpu, char* nombre) {
    t_pcb* pcb = cpu->pcb;
    t_mutex_simulado* m = buscar_mutex(nombre);

    if (m == NULL) {
        log_error(logger, "(%d) MUTEX_UNLOCK: mutex '%s' no existe (falta MUTEX_CREATE)", pcb->pid, nombre);
        responder_a_cpu(cpu, 0);
        finalizar_proceso(liberar_cpu(cpu), "MUTEX_INEXISTENTE");
        return;
    }
    if (m->owner == pcb) {
        liberar_mutex(m);
    } else {
        // no debería pasar, pero lo manejamos igual
        log_warning(logger, "(%d) MUTEX_UNLOCK '%s': este proceso no lo tiene tomado", pcb->pid, nombre);
    }
    responder_a_cpu(cpu, 1);
}

// ---------------- Largo plazo ----------------

// El proceso ya no tiene que estar en ninguna cola, CPU ni modulo de IO: aca se libera.
static void finalizar_proceso(t_pcb* pcb, const char* motivo) {
    registrar_fin_proceso(pcb->pid, motivo);
    pcb->estado = EXIT;

    // Si no se sueltan, los que los esperan quedan bloqueados para siempre
    for (int i = 0; i < list_size(lista_mutexes); i++) {
        t_mutex_simulado* m = list_get(lista_mutexes, i);
        if (m->owner == pcb) liberar_mutex(m);
    }

    if (pcb->existe_en_memoria) enviar_a_km(crear_pedido(FIN_PROCESO, pcb->pid));
    list_remove_element(lista_todos_pcb, pcb);
    free(pcb);
    pedir_revision_de_suspendidos(); // quedo memoria libre
}

// SIN el mutex. Crea el proceso y lo pasa a READY sin ninguna limitacion: los procesos
// inician sin memoria asignada, no hay grado de multiprogramacion que esperar.
static void crear_proceso(char* path, int prioridad) {
    t_pcb* pcb = calloc(1, sizeof(t_pcb));
    pcb->estado         = NEW;
    pcb->prioridad      = prioridad;
    pcb->prioridad_base = prioridad;

    tomar();
    pcb->pid = proximo_pid++;
    uint32_t pid = pcb->pid;
    list_add(lista_todos_pcb, pcb);
    log_info(logger, "## (%d) Se crea el proceso - Estado: NEW", pid);
    if (!prioridad_valida(prioridad)) {
        log_error(logger, "(%d) Prioridad %d fuera de rango (hay %d colas)", pid, prioridad, num_colas);
        finalizar_proceso(pcb, "PRIORIDAD_INVALIDA");
        soltar();
        return;
    }
    soltar();

    // Esperar a que KM termine de registrar el proceso antes de exponerlo al
    // planificador: si no, una CPU libre podria pedir su contexto antes de que exista.
    t_paquete* pedido = crear_pedido(INICIAR_PROCESO, pid);
    agregar_a_paquete(pedido, path, strlen(path) + 1);
    t_canal_km respuesta = pedir_a_km(&canal_simple, pedido);

    tomar();
    pcb->existe_en_memoria = respuesta.valor == 0;
    if (pcb->existe_en_memoria) {
        agregar_a_ready(pcb);
    } else {
        finalizar_proceso(pcb, "SCRIPT_INVALIDO");
    }
    soltar();
}

// ---------------- Mediano plazo ----------------

// Intenta traer de vuelta al proceso mas prioritario de SUSP_READY. Devuelve true si pudo.
// Suelta el mutex mientras espera a KM.
static bool desuspender_al_mas_prioritario(void) {
    t_pcb* candidato = NULL;
    for (int i = 0; i < list_size(cola_susp_ready); i++) {
        t_pcb* p = list_get(cola_susp_ready, i);
        if (p->suspension_en_curso) continue; // todavia se esta escribiendo en SWAP
        if (candidato == NULL || p->prioridad < candidato->prioridad) candidato = p;
    }
    if (candidato == NULL) return false;
    list_remove_element(cola_susp_ready, candidato);
    uint32_t pid = candidato->pid;

    soltar();
    t_canal_km respuesta = pedir_a_km(&canal_compactable, crear_pedido(DESSUSPENDER_PROCESO, pid));
    tomar();

    if (respuesta.codigo == PROCESO_DESSUSPENDIDO) {
        agregar_a_ready(candidato);
        return true;
    }
    log_warning(logger, "## (%d) No hay espacio suficiente para des-suspender.", pid);
    list_add_in_index(cola_susp_ready, 0, candidato);
    return false;
}

// SIN el mutex. Se despierta cuando puede haber memoria nueva. Es un hilo propio porque
// des-suspender puede disparar una compactacion, y esta espera a que las CPUs paren: si lo
// hiciera el hilo que atiende a una CPU, se esperaria a si mismo.
static void* hilo_planificador_mediano_plazo(void* arg) {
    (void) arg;
    tomar();
    while (1) {
        while (!revisar_suspendidos) esperar();
        revisar_suspendidos = false;
        while (desuspender_al_mas_prioritario()) continue;
    }
    return NULL;
}

// Argumentos para hilo_monitor_suspension: ademas del pid, viaja la "generacion" de
// bloqueo vigente al momento de crear el hilo (ver generacion_bloqueo en t_pcb).
typedef struct {
    uint32_t pid;
    int generacion_bloqueo;
} t_susp_args;

// SIN el mutex
static void* hilo_monitor_suspension(void* arg) {
    t_susp_args args = *(t_susp_args*) arg;
    free(arg);
    usleep_ei(suspension_timeout * 1000);

    // Si el proceso ya se desbloqueo y volvio a bloquear (o dejo de estar bloqueado)
    // desde que este hilo se creo, este timeout ya no aplica: es de un bloqueo viejo.
    tomar();
    t_pcb* pcb = buscar_pcb_por_pid(args.pid);
    bool corresponde = pcb != NULL && pcb->estado == BLOCK && pcb->generacion_bloqueo == args.generacion_bloqueo;
    if (corresponde) {
        log_info(logger, "## (%d) Timeout de IO alcanzado. Solicitando suspension a KM.", args.pid);
        // El estado cambia antes de pedirlo: si la IO termina mientras tanto, el proceso
        // pasa a SUSP_READY y no se ejecuta con la memoria a medio mover.
        cambiar_estado(pcb, SUSP_BLOCK);
        pcb->suspension_en_curso = true;
    }
    soltar();
    if (!corresponde) return NULL;

    pedir_a_km(&canal_simple, crear_pedido(SUSPENDER_PROCESO, args.pid));

    tomar();
    pcb = buscar_pcb_por_pid(args.pid); // se busca de nuevo: pudo haber terminado
    if (pcb != NULL) pcb->suspension_en_curso = false;
    pedir_revision_de_suspendidos();
    soltar();
    return NULL;
}

// ---------------- Entrada/salida ----------------

static bool se_desconecto(int socket) {
    char probe;
    ssize_t r = recv(socket, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
    return r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

// Primero busca el nombre exacto y despues uno que lo contenga: asi un módulo
// "STDIN_STDOUT" atiende las dos operaciones.
static t_io_modulo* buscar_modulo_io(char* nombre) {
    t_io_modulo* parecido = NULL;
    for (int i = 0; i < list_size(lista_modulos_io); i++) {
        t_io_modulo* mod = list_get(lista_modulos_io, i);
        if (mod->conectado && !mod->ocupado && se_desconecto(mod->socket)) {
            mod->conectado = false; // se cayo sin trabajo pendiente: que su hilo lo saque
            avisar();
        }
        if (!mod->conectado) continue;
        if (strcmp(mod->nombre, nombre) == 0) return mod;
        if (parecido == NULL && strstr(mod->nombre, nombre) != NULL) parecido = mod;
    }
    return parecido;
}

static void destruir_pedido_io(t_io_pedido* pedido) {
    free(pedido->bytes);
    free(pedido);
}

// Bloquea al proceso de la CPU y encola su pedido. Se queda con `bytes`.
static void bloquear_por_io(t_cpu* cpu, char* tipo, int param_int, void* bytes, uint32_t dir_logica) {
    t_pcb* pcb = liberar_cpu(cpu);
    t_io_modulo* mod = buscar_modulo_io(tipo);
    if (mod == NULL) {
        log_error(logger, "## IO '%s' no esta conectado", tipo);
        free(bytes);
        finalizar_proceso(pcb, "IO_NO_CONECTADA");
        return;
    }

    cambiar_estado(pcb, BLOCK);
    pcb->generacion_bloqueo++;

    t_io_pedido* pedido = malloc(sizeof(t_io_pedido));
    *pedido = (t_io_pedido) { .pcb = pcb, .tipo = tipo, .param_int = param_int,
                              .bytes = bytes, .dir_logica = dir_logica };
    list_add(mod->cola, pedido);
    avisar();

    t_susp_args* args = malloc(sizeof(t_susp_args));
    *args = (t_susp_args) { .pid = pcb->pid, .generacion_bloqueo = pcb->generacion_bloqueo };
    lanzar_hilo(hilo_monitor_suspension, args);
}

// SIN el mutex. Le manda el pedido al modulo y espera que termine. Devuelve false si se
// desconecto. En STDIN deja en `*leido` lo que se ingreso.
static bool hacer_io(int socket, t_io_pedido* pedido, uint32_t pid, void** leido) {
    int op_len = strlen(pedido->tipo) + 1;
    if (!enviar_todo(socket, &pid, sizeof(int)) ||
        !enviar_todo(socket, &op_len, sizeof(int)) ||
        !enviar_todo(socket, pedido->tipo, op_len) ||
        !enviar_todo(socket, &pedido->param_int, sizeof(int))) return false;

    if (pedido->bytes != NULL && !enviar_todo(socket, pedido->bytes, pedido->param_int)) return false;

    // Para STDIN, IO manda los caracteres leidos (bytes crudos, sin longitud ni op-code)
    // ANTES de la confirmacion final de "fin de IO".
    if (strcmp(pedido->tipo, "STDIN") == 0) {
        *leido = malloc(pedido->param_int + 1);
        if (!recibir_todo(socket, *leido, pedido->param_int)) return false;
    }

    int resultado;
    return recibir_todo(socket, &resultado, sizeof(int)) && resultado == 1;
}

// SIN el mutex
static bool escribir_en_km(uint32_t pid, uint32_t dir_logica, void* bytes, uint32_t tamanio) {
    t_paquete* pedido = crear_pedido(ESCRIBIR_MEMORIA, pid);
    agregar_numero(pedido, dir_logica);
    agregar_numero(pedido, tamanio);
    agregar_a_paquete(pedido, bytes, tamanio);
    return pedir_a_km(&canal_simple, pedido).valor == 1;
}

static void desbloquear_por_fin_de_io(t_pcb* pcb) {
    if (pcb->estado == SUSP_BLOCK) {
        log_info(logger, "## (%d) finalizó IO y pasa a SUSP. READY", pcb->pid);
        cambiar_estado(pcb, SUSP_READY);
        list_add(cola_susp_ready, pcb);
        pedir_revision_de_suspendidos();
    } else {
        log_info(logger, "## (%d) finalizó IO y pasa a READY", pcb->pid);
        agregar_a_ready(pcb);
    }
}

// SIN el mutex. Un hilo por modulo: atiende sus pedidos de a uno, en orden de llegada.
static void* hilo_modulo_io(void* arg) {
    t_io_modulo* mod = arg;

    tomar();
    while (1) {
        while (mod->conectado && list_is_empty(mod->cola)) esperar();
        if (!mod->conectado) break;

        t_io_pedido* pedido = list_remove(mod->cola, 0);
        uint32_t pid = pedido->pcb->pid;
        mod->ocupado = true;
        soltar();

        void* leido = NULL;
        bool termino = hacer_io(mod->socket, pedido, pid, &leido);
        bool escrito = true;
        if (termino) {
            log_info(logger, "## IO '%s' termino su tarea", mod->nombre);
            // Escribir lo leido por STDIN en Kernel Memory antes de liberar al proceso.
            if (leido != NULL) escrito = escribir_en_km(pid, pedido->dir_logica, leido, pedido->param_int);
        }
        free(leido);

        tomar();
        mod->ocupado   = false;
        mod->conectado = termino;
        if (!termino) {
            finalizar_proceso(pedido->pcb, "IO_DESCONECTADA");
        } else if (!escrito) {
            log_error(logger, "(%d) STDIN: no se pudo escribir en memoria", pid);
            finalizar_proceso(pedido->pcb, "SEG_FAULT");
        } else {
            desbloquear_por_fin_de_io(pedido->pcb);
        }
        destruir_pedido_io(pedido);
    }

    // Los que estaban esperando a este modulo ya no tienen quien los atienda
    log_error(logger, "## IO '%s' se desconecto", mod->nombre);
    list_remove_element(lista_modulos_io, mod);
    while (!list_is_empty(mod->cola)) {
        t_io_pedido* pedido = list_remove(mod->cola, 0);
        finalizar_proceso(pedido->pcb, "IO_DESCONECTADA");
        destruir_pedido_io(pedido);
    }
    soltar();

    close(mod->socket);
    list_destroy(mod->cola);
    free(mod);
    return NULL;
}

// ---------------- Syscalls ----------------

// Cada syscall recibe la CPU que la pidio (el proceso es cpu->pcb) y sus campos, ya
// validados: [0] pid, [1] nombre y despues los parametros. Se llaman CON el mutex; las que
// hablan con KM lo sueltan mientras esperan. Mientras tanto nadie mas toca cpu->pcb,
// porque la CPU no esta libre.

static int entero(t_list* campos, int posicion) {
    return *(int*) list_get(campos, posicion);
}

static void syscall_init_proc(t_cpu* cpu, t_list* campos) {
    char* path = list_get(campos, 2);
    int prioridad = entero(campos, 3);
    log_info(logger, "(%d) Creando nuevo proceso: %s con prioridad %d", cpu->pcb->pid, path, prioridad);
    soltar();
    crear_proceso(path, prioridad);
    tomar();
    devolver_proceso_a_cpu(cpu);
}

static void syscall_sleep(t_cpu* cpu, t_list* campos) {
    int tiempo_ms = entero(campos, 2);
    if (tiempo_ms < 0) {
        finalizar_proceso(liberar_cpu(cpu), "PARAMETRO_INVALIDO");
        return;
    }
    log_info(logger, "## (%d) - SLEEP %d ms: proceso bloqueado", cpu->pcb->pid, tiempo_ms);
    bloquear_por_io(cpu, "SLEEP", tiempo_ms, NULL, 0);
}

static void syscall_stdin(t_cpu* cpu, t_list* campos) {
    uint32_t dir_logica = entero(campos, 2);
    uint32_t tam        = entero(campos, 3);
    if (tam > MAX_BUFFER) {
        finalizar_proceso(liberar_cpu(cpu), "SEG_FAULT");
        return;
    }
    log_info(logger, "## (%d) - STDIN dir=%u tam=%u: proceso bloqueado", cpu->pcb->pid, dir_logica, tam);
    bloquear_por_io(cpu, "STDIN", tam, NULL, dir_logica);
}

// El Kernel Scheduler oficia de intermediario entre STDOUT y Kernel Memory: pide el
// contenido a imprimir antes de mandarlo a IO.
static void syscall_stdout(t_cpu* cpu, t_list* campos) {
    uint32_t pid        = cpu->pcb->pid;
    uint32_t dir_logica = entero(campos, 2);
    uint32_t tam        = entero(campos, 3);

    t_paquete* pedido = crear_pedido(LEER_MEMORIA, pid);
    agregar_numero(pedido, dir_logica);
    agregar_numero(pedido, tam);
    soltar();
    t_canal_km respuesta = pedir_a_km(&canal_simple, pedido);
    tomar();

    // ok, tamaño y bytes; si no se pudo leer viene solo el ok en 0
    if (list_size(respuesta.campos) < 3) {
        log_error(logger, "(%d) STDOUT: no se pudo leer memoria (dir=%u tam=%u)", pid, dir_logica, tam);
        list_destroy_and_destroy_elements(respuesta.campos, free);
        finalizar_proceso(liberar_cpu(cpu), "SEG_FAULT");
        return;
    }
    void* bytes = list_remove(respuesta.campos, 2);
    list_destroy_and_destroy_elements(respuesta.campos, free);

    log_info(logger, "## (%d) - STDOUT dir=%u tam=%u: proceso bloqueado", pid, dir_logica, tam);
    bloquear_por_io(cpu, "STDOUT", tam, bytes, dir_logica);
}

static void syscall_mem_alloc(t_cpu* cpu, t_list* campos) {
    uint32_t pid = cpu->pcb->pid;
    int id_seg   = entero(campos, 2);

    t_paquete* pedido = crear_pedido(CREAR_SEGMENTO, pid);
    agregar_numero(pedido, id_seg);
    agregar_numero(pedido, entero(campos, 3));
    soltar();
    int resultado = pedir_a_km(&canal_compactable, pedido).valor;
    tomar();

    if (resultado == -3) {
        // Sin memoria en todo el sistema: KM ya registro el segmento como pendiente. El
        // proceso pasa a SUSP_READY y se reintenta cuando algo libere memoria. Se pide una
        // revision ya mismo porque pudo liberarse mientras llegaba esta respuesta.
        log_info(logger, "(%d) Sin memoria para el segmento %d, pasa a SUSP_READY", pid, id_seg);
        t_pcb* pcb = liberar_cpu(cpu);
        cambiar_estado(pcb, SUSP_READY);
        list_add(cola_susp_ready, pcb);
        pedir_revision_de_suspendidos();
        return;
    }

    if (resultado == 0) {
        log_info(logger, "(%d) Segmento %d creado", pid, id_seg);
    } else {
        log_error(logger, "(%d) No se pudo crear el segmento %d", pid, id_seg);
    }
    devolver_proceso_a_cpu(cpu);
}

static void syscall_mem_free(t_cpu* cpu, t_list* campos) {
    uint32_t pid = cpu->pcb->pid;
    int id_seg   = entero(campos, 2);

    t_paquete* pedido = crear_pedido(ELIMINAR_SEGMENTO, pid);
    agregar_numero(pedido, id_seg);
    soltar();
    pedir_a_km(&canal_simple, pedido);
    tomar();

    log_info(logger, "(%d) Segmento %d eliminado", pid, id_seg);
    pedir_revision_de_suspendidos();
    devolver_proceso_a_cpu(cpu);
}

// No bloquea al proceso: la CPU no espera respuesta. Es el unico lugar que crea mutex: segun
// el enunciado no existen hasta que un proceso ejecuta MUTEX_CREATE. Si ya esta, no hace nada.
static void syscall_mutex_create(t_cpu* cpu, t_list* campos) {
    char* nombre = list_get(campos, 2);
    if (buscar_mutex(nombre) != NULL) return;

    t_mutex_simulado* m = calloc(1, sizeof(t_mutex_simulado));
    m->nombre     = string_duplicate(nombre);
    m->bloqueados = list_create();
    list_add(lista_mutexes, m);
    log_info(logger, "(%d) Mutex '%s' creado", cpu->pcb->pid, nombre);
}

// Para agregar una syscall alcanza con sumar una fila (ver recibir_campos para el formato).
static const struct {
    char* nombre;
    char* formato;
    void (*atender)(t_cpu*, t_list*);
    bool detiene_cpu; // la CPU deja de ejecutar hasta que le devolvamos un proceso
} SYSCALLS[] = {
    { "INIT_PROC",    "issi", syscall_init_proc,    true  },
    { "SLEEP",        "isi",  syscall_sleep,        true  },
    { "STDIN",        "isii", syscall_stdin,        true  },
    { "STDOUT",       "isii", syscall_stdout,       true  },
    { "MEM_ALLOC",    "isii", syscall_mem_alloc,    true  },
    { "MEM_FREE",     "isi",  syscall_mem_free,     true  },
    { "MUTEX_CREATE", "iss",  syscall_mutex_create, false },
};

static bool pid_correcto(t_cpu* cpu, t_list* campos) {
    return campos != NULL && cpu->pcb != NULL && cpu->pcb->pid == (uint32_t) entero(campos, 0);
}

static bool atender_syscall(t_cpu* cpu, const char* stream, int size) {
    t_list* encabezado = leer_campos(stream, size, "is*");
    if (encabezado == NULL) return false;
    char* nombre = list_get(encabezado, 1);

    bool atendida = false;
    for (size_t i = 0; !atendida && i < sizeof(SYSCALLS) / sizeof(SYSCALLS[0]); i++) {
        if (strcmp(SYSCALLS[i].nombre, nombre) != 0) continue;

        t_list* campos = leer_campos(stream, size, SYSCALLS[i].formato);
        if (campos == NULL) break;
        atendida = pid_correcto(cpu, campos);
        if (atendida) {
            log_info(logger, "## (%d) - Solicitó syscall: %s", cpu->pcb->pid, nombre);
            if (SYSCALLS[i].detiene_cpu) marcar_cpu_detenida(cpu);
            SYSCALLS[i].atender(cpu, campos);
        }
        list_destroy_and_destroy_elements(campos, free);
    }
    list_destroy_and_destroy_elements(encabezado, free);
    return atendida;
}

// Atiende un mensaje de la CPU. Devuelve false si esta mal formado o si habla de un
// proceso que esa CPU no tiene: no se puede seguir confiando en esa conexion.
static bool manejar_op_cpu(t_cpu* cpu, int cod_op, const char* stream, int size) {
    if (cod_op == SYSCALL) return atender_syscall(cpu, stream, size);

    bool lleva_texto = cod_op == MUTEX_LOCK || cod_op == MUTEX_UNLOCK || cod_op == ABORTAR_PROCESO;
    t_list* campos = leer_campos(stream, size, lleva_texto ? "is" : "i");
    bool valido = pid_correcto(cpu, campos);
    if (valido) {
        char* texto = lleva_texto ? list_get(campos, 1) : NULL;
        switch (cod_op) {
            case MUTEX_LOCK:      manejar_mutex_lock(cpu, texto);                     break;
            case MUTEX_UNLOCK:    manejar_mutex_unlock(cpu, texto);                   break;
            case INTERRUPCION:    atender_interrupcion(cpu);                          break;
            case ABORTAR_PROCESO: finalizar_proceso(liberar_cpu(cpu), texto);         break;
            case SEG_FAULT:       finalizar_proceso(liberar_cpu(cpu), "SEG_FAULT");   break;
            case FIN_PROCESO:     finalizar_proceso(liberar_cpu(cpu), "EXIT");        break;
            default:              valido = false;                                     break;
        }
    }
    if (campos != NULL) list_destroy_and_destroy_elements(campos, free);
    return valido;
}

// ---------------- Conexiones ----------------

// SIN el mutex. Atiende a una CPU hasta que se desconecta.
static void atender_cpu(int socket, int id) {
    t_cpu* cpu = calloc(1, sizeof(t_cpu));
    cpu->id               = id;
    cpu->socket           = socket;
    cpu->socket_interrupt = -1;

    tomar();
    list_add(cpus_conectadas, cpu);
    soltar();
    log_info(logger, "## CPU %d Conectada", id);

    int cod_op;
    bool seguir = true;
    while (seguir && (cod_op = recibir_operacion(socket)) != -1) {
        int size;
        char* stream = recibir_buffer(&size, socket);
        if (stream == NULL) break;
        tomar();
        seguir = manejar_op_cpu(cpu, cod_op, stream, size);
        soltar();
        free(stream);
        if (!seguir) log_error(logger, "## CPU %d: mensaje invalido (operacion %d)", id, cod_op);
    }

    tomar();
    log_warning(logger, "## CPU %d desconectada", id);
    list_remove_element(cpus_conectadas, cpu);
    t_pcb* pcb = liberar_cpu(cpu);
    if (pcb != NULL) finalizar_proceso(pcb, "CPU_DESCONECTADA");
    soltar();

    if (cpu->socket_interrupt != -1) close(cpu->socket_interrupt);
    close(socket);
    free(cpu);
}

// Una CPU se conecta dos veces con el mismo id: la segunda es el canal de interrupciones.
// Recien ahi puede recibir procesos, porque antes no habria forma de desalojarla.
// Devuelve false si ese id no esta esperando su segundo canal.
static bool conectar_canal_de_interrupciones(int socket, int id) {
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->id == id && cpu->socket_interrupt == -1) {
            cpu->socket_interrupt = socket;
            cpu->libre = true;
            avisar();
            return true;
        }
    }
    return false;
}

static bool existe_cpu(int id) {
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        if (((t_cpu*) list_get(cpus_conectadas, i))->id == id) return true;
    }
    return false;
}

// SIN el mutex. Un hilo por conexion, desde la identificacion: si se leyera en el
// accept(), un cliente que se conecta y no manda nada dejaria afuera a los demas.
static void* hilo_conexion(void* arg) {
    int socket = *(int*) arg;
    free(arg);

    int tipo, id;
    int ok = 1;
    if (!recibir_todo(socket, &tipo, sizeof(int))) tipo = -1;

    if (tipo == IO) {
        t_io_modulo* mod = calloc(1, sizeof(t_io_modulo));
        if (recibir_cadena(socket, mod->nombre, sizeof(mod->nombre)) && enviar_todo(socket, &ok, sizeof(int))) {
            mod->socket    = socket;
            mod->conectado = true;
            mod->cola      = list_create();
            tomar();
            list_add(lista_modulos_io, mod);
            soltar();
            log_info(logger, "## IO '%s' registrado (socket %d)", mod->nombre, socket);
            return hilo_modulo_io(mod);
        }
        log_error(logger, "## Modulo de IO con un nombre invalido, se rechaza");
        free(mod);

    } else if (tipo == CPU && recibir_todo(socket, &id, sizeof(int))) {
        tomar();
        bool conocida = existe_cpu(id);
        bool es_canal = conocida && conectar_canal_de_interrupciones(socket, id);
        soltar();

        if (es_canal) {
            enviar_todo(socket, &ok, sizeof(int));
            log_info(logger, "## CPU %d Conectada (canal de interrupciones)", id);
            return NULL; // el socket queda abierto, lo cierra atender_cpu
        }
        if (!conocida && enviar_todo(socket, &ok, sizeof(int))) {
            atender_cpu(socket, id);
            return NULL;
        }
        log_error(logger, "## Ya hay una CPU con el id %d, se rechaza la nueva", id);

    } else {
        log_warning(logger, "## Conexion de tipo desconocido: %d", tipo);
    }

    close(socket);
    return NULL;
}

// ---------------- Avisos de Kernel Memory ----------------

static void bsod(void) {
    log_error(logger, "BLUE SCREEN OF DEATH (BSOD): Corrupcion de memoria detectada. Finalizando sistema.");
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        registrar_fin_proceso(((t_pcb*) list_get(lista_todos_pcb, i))->pid, "BSOD");
    }
    exit(EXIT_FAILURE);
}

// Pausa el dispatch y desaloja a las CPUs que esten ejecutando. Las que estan en medio de
// una syscall ya estan paradas, no hace falta interrumpirlas.
static void iniciar_compactacion(void) {
    log_info(logger, "## Inicio de compactación");
    compactando = true;
    esperando_evacuacion = true;
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (!cpu->ejecutando) continue;
        cpu->pcb->motivo_desalojo = DESALOJO_POR_COMPACTACION;
        enviar_interrupcion(cpu);
    }
    confirmar_evacuacion_si_corresponde();
}

static void terminar_compactacion(void) {
    log_info(logger, "## Fin de compactación");
    compactando = false;
    pedir_revision_de_suspendidos();
}

// SIN el mutex. Es el unico hilo que lee el socket de Kernel Memory: nunca puede quedarse
// esperando una respuesta suya.
static void* hilo_escucha_memoria(void* arg) {
    (void) arg;
    bool conectado = true;
    while (conectado) {
        int cod_op = recibir_operacion(socket_kernel_memory);
        int valor;
        switch (cod_op) {
            case CORRUPCION_MEMORIA:
                tomar();
                bsod();
                break;
            case NUEVA_MEMORIA_DISPONIBLE:
                log_info(logger, "## Kernel Memory notifica: nueva memoria disponible");
                tomar();
                pedir_revision_de_suspendidos();
                soltar();
                break;
            case INICIAR_COMPACTACION:
                tomar();
                iniciar_compactacion();
                soltar();
                break;
            case FIN_COMPACTACION:
                tomar();
                terminar_compactacion();
                soltar();
                break;
            case SEGMENTO_CREADO:
            case PROCESO_DESSUSPENDIDO:
            case DESSUSPENSION_FALLIDA:
                conectado = recibir_todo(socket_kernel_memory, &valor, sizeof(int));
                if (conectado) entregar_respuesta(&canal_compactable, cod_op, valor, NULL);
                break;
            case PROCESO_INICIADO:
            case PROCESO_SUSPENDIDO:
            case SEGMENTO_ELIMINADO:
            case ESCRIBIR_MEMORIA:
                conectado = recibir_todo(socket_kernel_memory, &valor, sizeof(int));
                if (conectado) entregar_respuesta(&canal_simple, cod_op, valor, NULL);
                break;
            case LEER_MEMORIA: {
                int size;
                char* stream = recibir_buffer(&size, socket_kernel_memory);
                t_list* campos = stream == NULL ? NULL : leer_campos(stream, size, "iib"); // ok, tamaño, bytes
                if (stream != NULL && campos == NULL) campos = leer_campos(stream, size, "i"); // no se pudo leer
                free(stream);
                conectado = campos != NULL;
                if (conectado) entregar_respuesta(&canal_simple, cod_op, 0, campos);
                break;
            }
            default: // -1 si se corto; cualquier otra cosa ya no se puede interpretar
                conectado = false;
                break;
        }
    }
    log_error(logger, "Se perdio la conexion con Kernel Memory.");
    exit(EXIT_FAILURE);
}

// ---------------- Arranque ----------------

static void salir_por_config(char* motivo) {
    printf("ERROR en el archivo de configuracion: %s\n", motivo);
    exit(EXIT_FAILURE);
}

static bool algoritmo_de_cola_valido(char* algoritmo) {
    return strcmp(algoritmo, "FIFO") == 0 || strcmp(algoritmo, "RR") == 0;
}

void obtener_config(char* config_path) {
    config = config_create(config_path);
    if (config == NULL) salir_por_config("no se pudo encontrar o leer");

    puerto_escucha          = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level               = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
    ip_kernel_memory        = config_get_string_value(config, "IP_KERNEL_MEMORY");
    puerto_kernel_memory    = config_get_string_value(config, "PUERTO_KERNEL_MEMORY");
    algoritmo_planificacion = config_get_string_value(config, "PLANIFICATION_ALGORITHM");
    rr_quantum              = config_get_int_value(config, "RR_QUANTUM");
    suspension_timeout      = config_get_int_value(config, "SUSPENSION_TIMEOUT");
    hay_desalojo_entre_colas = config_has_property(config, "QUEUE_PREEMPTION") &&
                               strcmp(config_get_string_value(config, "QUEUE_PREEMPTION"), "TRUE") == 0;

    if (es_cmn()) {
        queues_algorithms = config_get_array_value(config, "QUEUES_ALGORITHMS");
        for (num_colas = 0; queues_algorithms[num_colas] != NULL; num_colas++) {
            if (!algoritmo_de_cola_valido(queues_algorithms[num_colas])) salir_por_config("QUEUES_ALGORITHMS");
        }
        if (num_colas == 0) salir_por_config("QUEUES_ALGORITHMS esta vacio");
    } else {
        if (!algoritmo_de_cola_valido(algoritmo_planificacion)) salir_por_config("PLANIFICATION_ALGORITHM");
        num_colas = 1;
        queues_algorithms = &algoritmo_planificacion;
    }
    if (rr_quantum <= 0) salir_por_config("RR_QUANTUM tiene que ser mayor a 0");
    if (suspension_timeout < 0) salir_por_config("SUSPENSION_TIMEOUT no puede ser negativo");
}

static void inicializar_planificador(void) {
    lista_todos_pcb            = list_create();
    cpus_conectadas            = list_create();
    cola_susp_ready            = list_create();
    lista_mutexes              = list_create();
    lista_modulos_io           = list_create();
    lista_procesos_finalizados = list_create();
    colas_ready                = malloc(sizeof(t_list*) * num_colas);
    for (int i = 0; i < num_colas; i++) colas_ready[i] = list_create();

    sem_init(&canal_simple.llego, 0, 0);
    sem_init(&canal_compactable.llego, 0, 0);
}

static bool conectar_a_kernel_memory(void) {
    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    int tipo = KS;
    int ok = 0;
    return socket_kernel_memory != -1 &&
           enviar_todo(socket_kernel_memory, &tipo, sizeof(int)) &&
           recibir_todo(socket_kernel_memory, &ok, sizeof(int)) && ok == 1;
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        printf("ERROR: Faltan parametros.\n");
        printf("Uso correcto: %s [Archivo Config] [Path Proceso Inicial]\n", argv[0]);
        return EXIT_FAILURE;
    }
    obtener_config(argv[1]);

    logger = log_create("kernel.log", "KERNEL", true, log_level);
    log_info(logger, "Path del proceso inicial seteado en: %s", argv[2]);

    int socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return EXIT_FAILURE;
    }
    if (!conectar_a_kernel_memory()) {
        log_error(logger, "No se pudo conectar a Kernel Memory en %s:%s", ip_kernel_memory, puerto_kernel_memory);
        return EXIT_FAILURE;
    }
    log_info(logger, "## Conectado a Kernel Memory");

    inicializar_planificador();
    lanzar_hilo(hilo_escucha_memoria, NULL);
    lanzar_hilo(hilo_planificador_mediano_plazo, NULL);
    lanzar_hilo(hilo_planificador_corto_plazo, NULL);
    crear_proceso(argv[2], 0);

    while (1) {
        int socket_cliente = accept(socket_servidor, NULL, NULL);
        if (socket_cliente < 0) {
            log_error(logger, "Error al aceptar una conexion");
            continue;
        }
        int* arg = malloc(sizeof(int));
        *arg = socket_cliente;
        lanzar_hilo(hilo_conexion, arg);
    }
}
