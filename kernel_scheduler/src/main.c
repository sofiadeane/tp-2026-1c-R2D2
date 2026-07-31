#include <scheduler.h>
#include <stdlib.h> 
#include <stdio.h>
#include <commons/collections/queue.h>
#include <pthread.h>
#include <semaphore.h>
#include <commons/collections/dictionary.h>
#include <time.h>
#include <errno.h>

// tanto sem_wait() como usleep() pueden retornar antes de lo esperado si al hilo le llega una señal
// mientras esperan (un EINTR). Si no se reintenta en ese caso, un hilo puede creer que ya paso el 
// timeout completo cuando en realidad se lo interrumpieron a mitad de camino Esto a veces estaba
// liberando un mutex de pedido a KM antes de que la respuesta real haya llegado (rompiendo todo y trayendo 
// basura/desincronizando el socket). Por eso todo sem_wait/usleep de espera real va a pasar por esto:
static void sem_wait_ei(sem_t* sem) {
    while (sem_wait(sem) == -1 && errno == EINTR) continue;
}

static void usleep_ei(useconds_t usec) {
    struct timespec ts;
    ts.tv_sec  = usec / 1000000;
    ts.tv_nsec = (usec % 1000000) * 1000;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) continue;
}

extern t_list* cpus_conectadas;
extern pthread_mutex_t mutex_cpus;

int socket_servidor;
char* puerto_escucha;
t_config* config;
int socket_io;
t_log* logger;
t_log_level log_level;
char* ip_kernel_memory;
char* puerto_kernel_memory;
int socket_kernel_memory;

char* path_proceso_inicial;

t_queue* cola_new;
pthread_mutex_t mutex_new;
sem_t sem_procesos_en_new;
sem_t sem_cpus_libres;

char* algoritmo_planificacion;
int rr_quantum;

t_queue** colas_ready;              
int num_colas;                      
char** queues_algorithms;           
pthread_mutex_t* mutexes_ready;     
sem_t* sem_procesos_en_ready;       
sem_t sem_procesos_en_ready_global;
pthread_mutex_t mutex_quantum;

pthread_mutex_t mutex_pedido_km;
sem_t sem_resultado_km;
int resultado_pedido_km;

// Resultado de SUSPENDER_PROCESO/DESSUSPENDER_PROCESO. Comparte mutex_pedido_km con
// lo de arriba (solo hago d a 1 pedido sincronico a KM), pero necesita su propio semaforo: 
// hilo_escucha_memoria es el unico que lee de socket_kernel_memory,
// asi que quien pidio la suspension nunca debe hacer recv() directo sobre ese socket.
sem_t sem_resultado_susp;
int resultado_susp_cod;

// Resultado de LEER_MEMORIA (STDOUT). Necesita su propio canal porque, a diferencia
// de SEGMENTO_CREADO/ELIMINADO/ESCRIBIR_MEMORIA, la respuesta trae un buffer de
// tamaño variable ademas del ok. Comparte mutex_pedido_km tmbn.
sem_t sem_resultado_lectura_mem;
int resultado_lectura_mem_ok;
void* resultado_lectura_mem_bytes;
uint32_t resultado_lectura_mem_tam;

// MEM_ALLOC (CREAR_SEGMENTO) y la desuspension son las unicas dos operaciones
// que pueden terminar disparando una compactacion en KM. Antes usaban
// mutex_pedido_km como todo el resto, pero ese mutex se mantiene agarrado
// durante TODO el ida y vuelta - y una compactacion depende de que OTRAS CPUs
// (hacienda STDOUT, STDIN, etc) completen su propio pedido a KM para poder
// liberarse y que la evacuacion termine. Si esas otras CPUs necesitan el mismo
// mutex_pedido_km para mandar su pedido, quedan esperando un mutex que nunca
// se libera -> deadlock. Por eso estas dos usan un mutex aparte, que solo las
// serializa entre ellas (para que no se pisen si las dos disparan compactacion
// a la vez) sin bloquear a nadie mas.
pthread_mutex_t mutex_operacion_compactable;
sem_t sem_resultado_mem_alloc;
int resultado_mem_alloc;

t_list* lista_modulos_io;
pthread_mutex_t mutex_lista_io;
t_list* lista_mutexes;
pthread_mutex_t mutex_lista_mutexes;
t_list* lista_todos_pcb;
pthread_mutex_t mutex_lista_todos_pcb;

// --- Variables globales para Mediano Plazo ---
int suspension_timeout;
t_queue* cola_susp_ready;
t_queue* cola_susp_block;
pthread_mutex_t mutex_susp_ready;
pthread_mutex_t mutex_susp_block;

// Compactacion: bloquea el dispatch mientras KM compacta
bool compactando = false;
pthread_mutex_t mutex_compactando = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t cond_compactacion_lista = PTHREAD_COND_INITIALIZER;

// Socket de la CPU que disparó el MEM_ALLOC que triggereó compactacion.
// Esa CPU ya no está ejecutando instrucciones (está bloqueada esperando
// la respuesta del SYSCALL), asi que no hay que mandarle interrupcion.
int socket_cpu_en_mem_alloc = -1;

// Registro de procesos finalizados (se imprime cada vez que termina uno)
typedef struct {
    uint32_t pid;
    char motivo[64];
} t_info_finalizado;
t_list* lista_procesos_finalizados;
pthread_mutex_t mutex_lista_finalizados = PTHREAD_MUTEX_INITIALIZER;

void registrar_fin_proceso(uint32_t pid, const char* motivo) {
    t_info_finalizado* info = malloc(sizeof(t_info_finalizado));
    info->pid = pid;
    strncpy(info->motivo, motivo, sizeof(info->motivo) - 1);
    info->motivo[sizeof(info->motivo) - 1] = '\0';

    pthread_mutex_lock(&mutex_lista_finalizados);
    list_add(lista_procesos_finalizados, info);

    int n = list_size(lista_procesos_finalizados);
    log_info(logger, "");
    log_info(logger, "=== Procesos finalizados (total: %d ) ===", n);
    for (int i = 0; i < n; i++) {
        t_info_finalizado* f = list_get(lista_procesos_finalizados, i);
        log_info(logger, "  [%d] [PID: %d] - Finalizado con motivo: %s", i + 1, f->pid, f->motivo);
    }
    log_info(logger, "=======================================");
    log_info(logger, "");

    pthread_mutex_unlock(&mutex_lista_finalizados);
}

t_cpu* obtener_proxima_cpu_libre();
void enviar_pcb_a_cpu(t_cpu* cpu, t_pcb* pcb);
void iniciar_hilo_quantum(t_pcb* pcb, t_cpu* cpu);
void* controlador_quantum(void* arg);
void enviar_interrupcion(int socket_cpu);
void intentar_desuspender_procesos(); // Prototipo
void* hilo_intentar_desuspender(void* arg); // Prototipo
void* hilo_esperar_evacuacion(void* arg); // Prototipo

bool proceso_sigue_en_ejecucion(int pid){
    t_pcb* pcb = buscar_pcb_por_pid(pid);
    if (pcb == NULL) return false;
    return (pcb->estado == EXEC && pcb->socket_cpu_asignada != -1);
}

void obtener_config(char* config_path){
    config = config_create(config_path);

    if (config == NULL) {
        printf("ERROR: No se pudo encontrar o leer el archivo de configuracion en: %s\n", config_path);
        exit(EXIT_FAILURE); 
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"IP_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
    algoritmo_planificacion = config_get_string_value(config, "PLANIFICATION_ALGORITHM");
    rr_quantum = config_get_int_value(config, "RR_QUANTUM");
    suspension_timeout = config_get_int_value(config, "SUSPENSION_TIMEOUT"); // <-- NUEVO

    if (strcmp(algoritmo_planificacion, "CMN") == 0) {
        queues_algorithms = config_get_array_value(config, "QUEUES_ALGORITHMS");
        num_colas = 0;
        while (queues_algorithms[num_colas] != NULL) {
            num_colas++;
        }
    } else {
        num_colas = 1;
        queues_algorithms = malloc(sizeof(char*) * 2);
        queues_algorithms[0] = algoritmo_planificacion;
        queues_algorithms[1] = NULL;
    }
}

void inicializar_colas_ready() {
    colas_ready = malloc(sizeof(t_queue*) * num_colas);
    mutexes_ready = malloc(sizeof(pthread_mutex_t) * num_colas);
    sem_procesos_en_ready = malloc(sizeof(sem_t) * num_colas);

    for (int i = 0; i < num_colas; i++) {
        colas_ready[i] = queue_create();
        pthread_mutex_init(&mutexes_ready[i], NULL);
        sem_init(&sem_procesos_en_ready[i], 0, 0);
    }
    sem_init(&sem_procesos_en_ready_global, 0, 0);
    pthread_mutex_init(&mutex_quantum, NULL);
    pthread_mutex_init(&mutex_pedido_km, NULL);
    sem_init(&sem_resultado_km, 0, 0);
    sem_init(&sem_resultado_susp, 0, 0);
    sem_init(&sem_resultado_lectura_mem, 0, 0);
    pthread_mutex_init(&mutex_operacion_compactable, NULL);
    sem_init(&sem_resultado_mem_alloc, 0, 0);
}

void mover_a_cola_correcta(t_pcb* pcb) {
    if (pcb->prioridad >= num_colas) {
        log_error(logger, "(%d) Prioridad %d fuera de rango. Finalizando proceso.",
                  pcb->pid, pcb->prioridad);
        finalizar_proceso(pcb, "PRIORIDAD_INVALIDA");
        return;
    }

    pthread_mutex_lock(&mutexes_ready[pcb->prioridad]);
    queue_push(colas_ready[pcb->prioridad], pcb);
    pthread_mutex_unlock(&mutexes_ready[pcb->prioridad]);

    sem_post(&sem_procesos_en_ready_global);
    sem_post(&sem_procesos_en_ready[pcb->prioridad]);
}

void reubicar_en_cola(t_pcb* pcb, int nueva_prioridad) {
    if (pcb == NULL) return;

    int prioridad_actual = pcb->prioridad;
    if (prioridad_actual == nueva_prioridad) return;

    if (pcb->estado == EXEC) {
        pcb->prioridad = nueva_prioridad;
        return;
    }

    if (pcb->estado == READY) {
        pthread_mutex_lock(&mutexes_ready[prioridad_actual]);

        t_queue* cola_origen = colas_ready[prioridad_actual];
        t_queue* cola_temp = queue_create();
        bool encontrado = false;

        while (!queue_is_empty(cola_origen)) {
            t_pcb* p = queue_pop(cola_origen);

            if (p->pid == pcb->pid && !encontrado) {
                encontrado = true;
                continue;
            }

            queue_push(cola_temp, p);
        }

        while (!queue_is_empty(cola_temp))
            queue_push(cola_origen, queue_pop(cola_temp));

        queue_destroy(cola_temp);
        pthread_mutex_unlock(&mutexes_ready[prioridad_actual]);
    }

    pcb->prioridad = nueva_prioridad;

    if (pcb->estado == READY) {
        pthread_mutex_lock(&mutexes_ready[nueva_prioridad]);
        queue_push(colas_ready[nueva_prioridad], pcb);
        pthread_mutex_unlock(&mutexes_ready[nueva_prioridad]);

        sem_post(&sem_procesos_en_ready_global);
        sem_post(&sem_procesos_en_ready[nueva_prioridad]);
    }
}

void agregar_a_ready(t_pcb* pcb) {
    int prioridad = pcb->prioridad;
    if (prioridad >= num_colas) {
        log_error(logger, "(%d) Prioridad %d fuera de rango. Finalizando proceso.", pcb->pid, prioridad);
        finalizar_proceso(pcb, "PRIORIDAD_INVALIDA");
        return;
    }

    pcb->cola_original = pcb->prioridad; 
    pthread_mutex_lock(&mutexes_ready[prioridad]);
    queue_push(colas_ready[prioridad], pcb);
    pthread_mutex_unlock(&mutexes_ready[prioridad]);

    sem_post(&sem_procesos_en_ready_global);
    sem_post(&sem_procesos_en_ready[prioridad]);

    if (strcmp(algoritmo_planificacion, "CMN") == 0) {
        char* preemption = config_get_string_value(config, "QUEUE_PREEMPTION");
        if (preemption != NULL && strcmp(preemption, "TRUE") == 0) {
            t_pcb* pcb_exec = obtener_proceso_en_exec();
            if (pcb_exec != NULL && pcb_exec->prioridad > prioridad) {
                log_info(logger, "## (%d) Prioridad: %d - Desalojado por cola más prioritaria por el proceso %d con prioridad %d",
                         pcb_exec->pid, pcb_exec->prioridad, pcb->pid, prioridad);
                desalojar_por_prioridad(pcb_exec);
            }
        }
    }
}

t_pcb* seleccionar_proceso_cmn() {
    for (int i = 0; i < num_colas; i++) {
        pthread_mutex_lock(&mutexes_ready[i]);
        if (!queue_is_empty(colas_ready[i])) {
            t_pcb* pcb = queue_pop(colas_ready[i]);
            pthread_mutex_unlock(&mutexes_ready[i]);
            return pcb;
        }
        pthread_mutex_unlock(&mutexes_ready[i]);
    }
    return NULL;
}

void bsod() {
    log_error(logger, "BLUE SCREEN OF DEATH (BSOD): Corrupcion de memoria detectada. Finalizando sistema.");

    // Copiar los punteros antes de finalizar: finalizar_proceso() saca cada pcb
    // de lista_todos_pcb, asi que recorrer la lista original mientras se achica
    // salteria procesos.
    pthread_mutex_lock(&mutex_lista_todos_pcb);
    t_list* copia = list_create();
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        list_add(copia, list_get(lista_todos_pcb, i));
    }
    pthread_mutex_unlock(&mutex_lista_todos_pcb);

    for (int i = 0; i < list_size(copia); i++) {
        finalizar_proceso((t_pcb*) list_get(copia, i), "BSOD");
    }
    list_destroy(copia);

    exit(EXIT_FAILURE);
}

void* hilo_escucha_memoria(void* arg) {
    int cod_op;
    while(1) {
        cod_op = recibir_operacion(socket_kernel_memory);
        
        switch (cod_op) {
            case CORRUPCION_MEMORIA:
                bsod();
                break;
            case NUEVA_MEMORIA_DISPONIBLE: {
                log_info(logger, "## Kernel Memory notifica: nueva memoria disponible");
                // intentar_desuspender_procesos() manda un pedido sincronico a KM y espera
                // la respuesta a traves de este mismo hilo (hilo_escucha_memoria). Si se
                // llamara inline aca, este hilo quedaria esperando un semaforo que solo el
                // mismo puede liberar al seguir leyendo el socket -> deadlock. Por eso se
                // dispara en un hilo aparte, igual que hilo_monitor_suspension.
                pthread_t hilo_desusp;
                pthread_create(&hilo_desusp, NULL, hilo_intentar_desuspender, NULL);
                pthread_detach(hilo_desusp);
                break;
            }
            case SEGMENTO_CREADO:
                // Usa su propio canal (mutex_operacion_compactable / sem_resultado_mem_alloc):
                // ver el comentario ahi arriba sobre por que MEM_ALLOC no puede compartir
                // mutex_pedido_km con el resto.
                recv(socket_kernel_memory, &resultado_mem_alloc, sizeof(int), MSG_WAITALL);
                sem_post(&sem_resultado_mem_alloc);
                break;
            case PROCESO_INICIADO:
            case SEGMENTO_ELIMINADO:
            case ESCRIBIR_MEMORIA:
                recv(socket_kernel_memory, &resultado_pedido_km, sizeof(int), MSG_WAITALL);
                sem_post(&sem_resultado_km);
                break;
            case LEER_MEMORIA: {
                t_list* datos = recibir_paquete(socket_kernel_memory);
                resultado_lectura_mem_ok = *(int*) list_get(datos, 0);
                if (resultado_lectura_mem_ok) {
                    resultado_lectura_mem_tam = *(uint32_t*) list_get(datos, 1);
                    resultado_lectura_mem_bytes = malloc(resultado_lectura_mem_tam);
                    memcpy(resultado_lectura_mem_bytes, list_get(datos, 2), resultado_lectura_mem_tam);
                } else {
                    resultado_lectura_mem_bytes = NULL;
                    resultado_lectura_mem_tam = 0;
                }
                list_destroy_and_destroy_elements(datos, free);
                sem_post(&sem_resultado_lectura_mem);
                break;
            }
            case PROCESO_SUSPENDIDO:
            case PROCESO_DESSUSPENDIDO:
            case DESSUSPENSION_FALLIDA: {
                int pid_echo;
                recv(socket_kernel_memory, &pid_echo, sizeof(int), MSG_WAITALL);
                resultado_susp_cod = cod_op;
                sem_post(&sem_resultado_susp);
                break;
            }
            case INICIAR_COMPACTACION: {
                log_info(logger, "## Inicio de compactación");

                // Pausar el dispatch mientras dure la compactacion
                pthread_mutex_lock(&mutex_compactando);
                compactando = true;
                pthread_mutex_unlock(&mutex_compactando);

                // El resto (marcar/desalojar CPUs, esperar a que se liberen y avisarle
                // a KM) se dispara en un hilo aparte: este hilo (hilo_escucha_memoria)
                // es el UNICO que lee las respuestas que manda KM (por ej. la de un
                // LEER_MEMORIA de un STDOUT). Si nos quedaramos aca esperando a que las
                // CPUs se liberen, dejariamos de leer esas respuestas - y alguna de esas
                // CPUs puede necesitar justo esa respuesta para terminar su syscall y
                // liberarse. Mismo motivo que hilo_intentar_desuspender (ver comentario
                // en NUEVA_MEMORIA_DISPONIBLE).
                pthread_t hilo_evac;
                pthread_create(&hilo_evac, NULL, hilo_esperar_evacuacion, NULL);
                pthread_detach(hilo_evac);
                break;
            }
            case FIN_COMPACTACION: {
                log_info(logger, "## Fin de compactación");

                pthread_mutex_lock(&mutex_compactando);
                compactando = false;
                pthread_cond_broadcast(&cond_compactacion_lista);
                pthread_mutex_unlock(&mutex_compactando);

                // La compactacion es uno de los 3 disparadores de des-suspension (junto
                // con liberar memoria y conectar un memory stick nuevo). Se dispara en un
                // hilo aparte por el mismo motivo que NUEVA_MEMORIA_DISPONIBLE: este hilo
                // es el unico que lee socket_kernel_memory, y intentar_desuspender_procesos()
                // espera una respuesta que solo el mismo podria postear -> deadlock si se
                // llamara inline.
                pthread_t hilo_desusp_compactacion;
                pthread_create(&hilo_desusp_compactacion, NULL, hilo_intentar_desuspender, NULL);
                pthread_detach(hilo_desusp_compactacion);
                break;
            }
            case -1:
                log_error(logger, "Se perdio la conexion con Kernel Memory.");
                exit(EXIT_FAILURE);
                break;
            default:
                log_warning(logger, "Operacion desconocida recibida desde Memoria: %d", cod_op);
                break;
        }
    }
    return NULL;
}

void* hilo_planificador_largo_plazo(void* arg) {
    while(1) {
        // NEW -> READY sin ninguna limitacion (los procesos inician sin memoria
        // asignada): no hay grado de multiprogramacion que esperar.
        sem_wait_ei(&sem_procesos_en_new);

        pthread_mutex_lock(&mutex_new);
        t_pcb* pcb = queue_pop(cola_new);
        pthread_mutex_unlock(&mutex_new);

        pcb->estado = READY;
        pcb->quantum_restante = rr_quantum;
        agregar_a_ready(pcb);

        log_info(logger, "## (%d) Pasa del estado NEW al estado READY", pcb->pid);
    }
    return NULL;
}

void* hilo_planificador_corto_plazo(void* arg) {
    while (1) {
        // Bloquear dispatch mientras KM compacta
        pthread_mutex_lock(&mutex_compactando);
        while (compactando) {
            pthread_cond_wait(&cond_compactacion_lista, &mutex_compactando);
        }
        pthread_mutex_unlock(&mutex_compactando);

        sem_wait_ei(&sem_procesos_en_ready_global);
        sem_wait_ei(&sem_cpus_libres);

        t_pcb* pcb_a_ejecutar = NULL;
        
        if (strcmp(algoritmo_planificacion, "CMN") == 0) {
            pcb_a_ejecutar = seleccionar_proceso_cmn();
        } else {
            pthread_mutex_lock(&mutexes_ready[0]);
            pcb_a_ejecutar = queue_pop(colas_ready[0]);
            pthread_mutex_unlock(&mutexes_ready[0]);
        }

        if (pcb_a_ejecutar == NULL) {
            sem_post(&sem_cpus_libres);
            continue;
        }

        pcb_a_ejecutar->estado = EXEC;
        pcb_a_ejecutar->tiempo_inicio_exec = time(NULL);
        log_info(logger, "## (%d) Pasa del estado READY al estado EXEC", pcb_a_ejecutar->pid);

        t_cpu* cpu_libre = obtener_proxima_cpu_libre();
        pcb_a_ejecutar->socket_cpu_asignada = cpu_libre->socket;

        enviar_pcb_a_cpu(cpu_libre, pcb_a_ejecutar);

        if (strcmp(algoritmo_planificacion, "RR") == 0 ||
            (strcmp(algoritmo_planificacion, "CMN") == 0 && 
             strcmp(queues_algorithms[pcb_a_ejecutar->prioridad], "RR") == 0)) {
            iniciar_hilo_quantum(pcb_a_ejecutar, cpu_libre);
        }
    }
    return NULL;
}

void desalojar_por_prioridad(t_pcb* pcb_desalojado) {
    if (pcb_desalojado == NULL || pcb_desalojado->socket_cpu_asignada == -1) return;
    
    pcb_desalojado->motivo_desalojo = DESALOJO_POR_PRIORIDAD;
    pthread_mutex_lock(&mutex_cpus);
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->socket == pcb_desalojado->cpu_socket) {
            enviar_interrupcion(cpu->socket_interrupt);
            break;
        }
    }
    pthread_mutex_unlock(&mutex_cpus);
}

t_pcb* obtener_proceso_en_exec() {
    pthread_mutex_lock(&mutex_lista_todos_pcb);
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        t_pcb* pcb = list_get(lista_todos_pcb, i);
        if (pcb->estado == EXEC) {
            pthread_mutex_unlock(&mutex_lista_todos_pcb);
            return pcb;
        }
    }
    pthread_mutex_unlock(&mutex_lista_todos_pcb);
    return NULL;
}

t_cpu* obtener_proxima_cpu_libre() {
    pthread_mutex_lock(&mutex_cpus);
    for(int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if(cpu->libre) {
            cpu->libre = false;
            pthread_mutex_unlock(&mutex_cpus);
            return cpu;
        }
    }
    pthread_mutex_unlock(&mutex_cpus);
    return NULL;
}

void enviar_pcb_a_cpu(t_cpu* cpu, t_pcb* pcb) {
    pcb->cpu_socket = cpu->socket;
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = EJECUTAR_PROCESO;
    agregar_a_paquete(paquete, &(pcb->pid), sizeof(uint32_t));
    agregar_a_paquete(paquete, &(pcb->program_counter), sizeof(uint32_t));
    agregar_a_paquete(paquete, &(pcb->prioridad), sizeof(int));
    enviar_paquete(paquete, cpu->socket);
    eliminar_paquete(paquete);
}

void crear_proceso_inicial(char* path) {
    t_pcb* pcb_inicial = malloc(sizeof(t_pcb));
    pcb_inicial->pid = 0;
    pcb_inicial->prioridad = 0; 
    pcb_inicial->estado = NEW;
    pcb_inicial->program_counter = 0;
    pcb_inicial->socket_cpu_asignada = -1;
    pcb_inicial->cpu_socket = -1;
    pcb_inicial->tiempo_inicio_exec = 0;
    pcb_inicial->motivo_desalojo = 0;
    pcb_inicial->generacion_bloqueo = 0;

    log_info(logger, "## (%d) Se crea el proceso - Estado: NEW", pcb_inicial->pid);

    pthread_mutex_lock(&mutex_lista_todos_pcb);
    list_add(lista_todos_pcb, pcb_inicial);
    pthread_mutex_unlock(&mutex_lista_todos_pcb);

    pthread_mutex_lock(&mutex_new);
    queue_push(cola_new, pcb_inicial);
    pthread_mutex_unlock(&mutex_new);

    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = INICIAR_PROCESO;
    agregar_a_paquete(paquete, &(pcb_inicial->pid), sizeof(uint32_t));
    agregar_a_paquete(paquete, path, strlen(path) + 1);
    pthread_mutex_lock(&mutex_pedido_km);
    enviar_paquete(paquete, socket_kernel_memory);
    eliminar_paquete(paquete);
    // Esperar a que KM termine de registrar el proceso antes de exponerlo al
    // planificador: si no, una CPU libre podria pedir su contexto antes de que
    // exista en lista_procesos (race condition).
    sem_wait_ei(&sem_resultado_km);
    pthread_mutex_unlock(&mutex_pedido_km);

    sem_post(&sem_procesos_en_new);
}

void crear_nuevo_proceso(char* path, int prioridad) {
    uint32_t nuevo_pid = 1;
    pthread_mutex_lock(&mutex_lista_todos_pcb);
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        t_pcb* p = list_get(lista_todos_pcb, i);
        if (p->pid >= nuevo_pid) nuevo_pid = p->pid + 1;
    }
    pthread_mutex_unlock(&mutex_lista_todos_pcb);

    t_pcb* nuevo_pcb = malloc(sizeof(t_pcb));
    nuevo_pcb->pid = nuevo_pid;
    nuevo_pcb->prioridad = prioridad;
    nuevo_pcb->estado = NEW;
    nuevo_pcb->program_counter = 0;
    nuevo_pcb->socket_cpu_asignada = -1;
    nuevo_pcb->cpu_socket = -1;
    nuevo_pcb->tiempo_inicio_exec = 0;
    nuevo_pcb->quantum_restante = rr_quantum;
    nuevo_pcb->cola_original = prioridad;
    nuevo_pcb->motivo_desalojo = 0;
    nuevo_pcb->generacion_bloqueo = 0;

    log_info(logger, "## (%d) Se crea el proceso - Estado: NEW", nuevo_pid);

    pthread_mutex_lock(&mutex_lista_todos_pcb);
    list_add(lista_todos_pcb, nuevo_pcb);
    pthread_mutex_unlock(&mutex_lista_todos_pcb);

    pthread_mutex_lock(&mutex_new);
    queue_push(cola_new, nuevo_pcb);
    pthread_mutex_unlock(&mutex_new);

    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = INICIAR_PROCESO;
    agregar_a_paquete(paquete, &(nuevo_pcb->pid), sizeof(uint32_t));
    agregar_a_paquete(paquete, path, strlen(path) + 1);
    pthread_mutex_lock(&mutex_pedido_km);
    enviar_paquete(paquete, socket_kernel_memory);
    eliminar_paquete(paquete);
    // Esperar a que KM termine de registrar el proceso antes de exponerlo al
    // planificador: si no, una CPU libre podria pedir su contexto antes de que
    // exista en lista_procesos (race condition).
    sem_wait_ei(&sem_resultado_km);
    pthread_mutex_unlock(&mutex_pedido_km);

    sem_post(&sem_procesos_en_new);
}

void* controlador_quantum(void* arg) {
    t_quantum_args* args = (t_quantum_args*)arg;
    usleep_ei(rr_quantum * 1000);
    if (proceso_sigue_en_ejecucion(args->pid)) {
        log_info(logger, "## (%d) - Desalojado por fin de quantum", args->pid);
        enviar_interrupcion(args->cpu_socket);
    }
    free(args);
    return NULL;
}

void iniciar_hilo_quantum(t_pcb* pcb, t_cpu* cpu) {
    pthread_t thread_quantum;
    t_quantum_args* args = malloc(sizeof(t_quantum_args));
    args->pid = pcb->pid;
    args->cpu_socket = cpu->socket_interrupt;
    pthread_create(&thread_quantum, NULL, controlador_quantum, (void*)args);
    pthread_detach(thread_quantum);
}

void enviar_interrupcion(int socket_interrupt) {
    if (socket_interrupt == -1) return;
    op_code codigo = INTERRUPCION;
    send(socket_interrupt, &codigo, sizeof(op_code), 0);
}

// Reencola al proceso desalojado por compactacion al FRENTE de su cola (no al final),
// para que retome apenas termine la compactacion en vez de esperar a los que ya estaban.
void desalojo_por_compactacion(t_pcb* pcb) {
    pthread_mutex_lock(&mutexes_ready[pcb->prioridad]);
    t_queue* cola = colas_ready[pcb->prioridad];
    t_queue* temp = queue_create();
    queue_push(temp, pcb);
    while (!queue_is_empty(cola)) {
        queue_push(temp, queue_pop(cola));
    }
    colas_ready[pcb->prioridad] = temp;
    queue_destroy(cola);
    pthread_mutex_unlock(&mutexes_ready[pcb->prioridad]);

    pcb->estado = READY;
    sem_post(&sem_procesos_en_ready[pcb->prioridad]);
    sem_post(&sem_procesos_en_ready_global);
}

void recibir_pcb_de_cpu(t_pcb* pcb_actualizado, op_code motivo) {
    // Caso de carrera: la interrupcion (por quantum o por desalojo de prioridad) y una
    // syscall/IO que ya libero a este proceso por su cuenta llegan casi simultaneamente.
    // Si el proceso ya no esta EXEC (paso a BLOCK, READY, SUSP_* por otro camino), esta
    // interrupcion es vieja: ignorarla, sino se vuelve a encolar/liberar un PCB que ya
    // fue manejado (double agregar_a_ready / doble sem_post de la CPU).
    if (motivo == INTERRUPCION && pcb_actualizado->estado != EXEC) {
        log_info(logger, "(%d) - Interrupcion ignorada: proceso ya no esta en EXEC (estado actual %d)", pcb_actualizado->pid, pcb_actualizado->estado);
        return;
    }

    pthread_mutex_lock(&mutex_cpus);
    for(int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if(cpu->socket == pcb_actualizado->cpu_socket) {
            cpu->libre = true;
            break;
        }
    }
    pthread_mutex_unlock(&mutex_cpus);
    sem_post(&sem_cpus_libres);
    pcb_actualizado->socket_cpu_asignada = -1;
    
    switch(motivo) {
        case INTERRUPCION:
            if (pcb_actualizado->motivo_desalojo == DESALOJO_POR_PRIORIDAD) {
                pcb_actualizado->motivo_desalojo = 0;
                pcb_actualizado->estado = READY;
                agregar_a_ready(pcb_actualizado);
                log_info(logger, "## (%d) - Desalojado por prioridad", pcb_actualizado->pid);
            } else if (pcb_actualizado->motivo_desalojo == DESALOJO_POR_COMPACTACION) {
                pcb_actualizado->motivo_desalojo = 0;
                desalojo_por_compactacion(pcb_actualizado);
                log_info(logger, "## (%d) - Desalojado por compactacion, vuelve al frente de READY", pcb_actualizado->pid);
            } else {
                pcb_actualizado->estado = READY;
                agregar_a_ready(pcb_actualizado);
                log_info(logger, "## (%d) - Desalojado por fin de quantum", pcb_actualizado->pid);
            }
            break;
            
        case SEG_FAULT:
            finalizar_proceso(pcb_actualizado, "SEG_FAULT");
            break;

        case FIN_PROCESO:
            finalizar_proceso(pcb_actualizado, "EXIT");
            break;
            
        case SYSCALL:
            break;
            
        default:
            log_warning(logger, "Motivo desconocido: %d", motivo);
            break;
    }
}

void* hilo_atender_cpu(void* arg) {
    int socket_cpu = *(int*)arg;
    free(arg);
    int cod_op;
    while ((cod_op = recibir_operacion(socket_cpu)) != -1) {
        manejar_op_cpu(socket_cpu, cod_op);
    }
    log_warning(logger, "## CPU desconectada (socket %d)", socket_cpu);
    return NULL;
}

void escuchar_conexiones() {
    while (1) {
        int socket_cliente = esperar_conexion(socket_servidor);
        int tipo;
        recv(socket_cliente, &tipo, sizeof(int), 0);
        int ok = 1;

        if (tipo == IO) {
            int largo;
            recv(socket_cliente, &largo, sizeof(int), 0);
            char nombre[100];
            recv(socket_cliente, nombre, largo, 0);
            nombre[largo] = '\0';
            send(socket_cliente, &ok, sizeof(int), 0);
            registrar_modulo_io(socket_cliente, nombre);
        }
        else if (tipo == CPU) {
            int cpu_id;
            recv(socket_cliente, &cpu_id, sizeof(int), 0);
            send(socket_cliente, &ok, sizeof(int), 0);

            pthread_mutex_lock(&mutex_cpus);
            t_cpu* cpu_existente = NULL;
            for (int i = 0; i < list_size(cpus_conectadas); i++) {
                t_cpu* cpu = list_get(cpus_conectadas, i);
                if (cpu->id == cpu_id) { cpu_existente = cpu; break; }
            }

            if (cpu_existente != NULL) {
                cpu_existente->socket_interrupt = socket_cliente;
                pthread_mutex_unlock(&mutex_cpus);
                log_info(logger, "## CPU %d Conectada (canal de interrupciones)", cpu_id);
            } else {
                pthread_mutex_unlock(&mutex_cpus);
                registrar_cpu(socket_cliente, cpu_id);
                log_info(logger, "## CPU %d Conectada", cpu_id);
                int* socket_heap = malloc(sizeof(int));
                *socket_heap = socket_cliente;
                pthread_t hilo;
                pthread_create(&hilo, NULL, hilo_atender_cpu, socket_heap);
                pthread_detach(hilo);
            }
        }
        else {
            log_warning(logger, "## Conexion de tipo desconocido: %d", tipo);
            close(socket_cliente);
        }
    }
}

// --- Logica de suspension y planificador Mediano Plazo ---

// Argumentos para hilo_monitor_suspension: ademas del pid, viaja la "generacion" de
// bloqueo vigente al momento de crear el hilo (ver generacion_bloqueo en t_pcb).
typedef struct {
    uint32_t pid;
    int generacion_bloqueo;
} t_susp_args;

void* hilo_monitor_suspension(void* arg) {
    t_susp_args* args = (t_susp_args*)arg;
    uint32_t pid = args->pid;
    int generacion_bloqueo = args->generacion_bloqueo;
    free(args);

    usleep_ei(suspension_timeout * 1000);

    t_pcb* pcb = buscar_pcb_por_pid(pid);
    if (pcb == NULL) return NULL;

    // Si el proceso ya se desbloqueo y volvio a bloquear (o dejo de estar bloqueado)
    // desde que este hilo se creo, este timeout ya no aplica: es de un bloqueo viejo.
    if (pcb->estado == BLOCK && pcb->generacion_bloqueo == generacion_bloqueo) {
        log_info(logger, "## (%d) Timeout de IO alcanzado. Solicitando suspension a KM.", pcb->pid);
        
        pthread_mutex_lock(&mutex_pedido_km);
        t_paquete* pedido = crear_paquete();
        pedido->codigo_operacion = SUSPENDER_PROCESO;
        agregar_a_paquete(pedido, &(pcb->pid), sizeof(uint32_t));
        enviar_paquete(pedido, socket_kernel_memory);
        eliminar_paquete(pedido);

        sem_wait_ei(&sem_resultado_susp);
        int resp_cod = resultado_susp_cod;
        pthread_mutex_unlock(&mutex_pedido_km);

        if (resp_cod == PROCESO_SUSPENDIDO) {
            pcb->estado = SUSP_BLOCK;
            
            pthread_mutex_lock(&mutex_susp_block);
            queue_push(cola_susp_block, pcb);
            pthread_mutex_unlock(&mutex_susp_block);
            
            log_info(logger, "## (%d) Pasa del estado BLOCK al estado SUSP_BLOCK", pcb->pid);
        }
    }
    return NULL;
}

void* hilo_intentar_desuspender(void* arg) {
    (void)arg;
    intentar_desuspender_procesos();
    return NULL;
}

// Dispara los desalojos y espera a que todas las CPUs afectadas se liberen
// antes de confirmarle a KM que puede compactar. Corre en su propio hilo
// (ver comentario en el case INICIAR_COMPACTACION) para no bloquear a
// hilo_escucha_memoria, que tiene que seguir leyendo el socket mientras tanto.
void* hilo_esperar_evacuacion(void* arg) {
    (void)arg;

    // Marcar como "desalojo por compactacion" a todos los procesos en EXEC
    // excepto el que está esperando la respuesta del MEM_ALLOC (ya está pausado)
    pthread_mutex_lock(&mutex_lista_todos_pcb);
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        t_pcb* p = list_get(lista_todos_pcb, i);
        if (p->estado == EXEC && p->cpu_socket != socket_cpu_en_mem_alloc) {
            p->motivo_desalojo = DESALOJO_POR_COMPACTACION;
        }
    }
    pthread_mutex_unlock(&mutex_lista_todos_pcb);

    // Enviar interrupcion a las CPUs activas (excepto la que hizo MEM_ALLOC)
    pthread_mutex_lock(&mutex_cpus);
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (!cpu->libre && cpu->socket != socket_cpu_en_mem_alloc) {
            enviar_interrupcion(cpu->socket_interrupt);
        }
    }
    pthread_mutex_unlock(&mutex_cpus);

    // Esperar a que todas las CPUs desalojadas devuelvan sus procesos
    bool all_libre = false;
    while (!all_libre) {
        usleep(5000);
        pthread_mutex_lock(&mutex_cpus);
        all_libre = true;
        for (int i = 0; i < list_size(cpus_conectadas); i++) {
            t_cpu* cpu = list_get(cpus_conectadas, i);
            if (!cpu->libre && cpu->socket != socket_cpu_en_mem_alloc) {
                all_libre = false;
                break;
            }
        }
        pthread_mutex_unlock(&mutex_cpus);
    }

    // Confirmar a KM que las CPUs estan desalojadas
    int cod = CPUS_DESALOJADAS;
    send(socket_kernel_memory, &cod, sizeof(int), 0);
    return NULL;
}

void intentar_desuspender_procesos() {
    pthread_mutex_lock(&mutex_susp_ready);
    
    if (queue_is_empty(cola_susp_ready)) {
        pthread_mutex_unlock(&mutex_susp_ready);
        return;
    }

    t_queue* temp_q = queue_create();
    t_pcb* candidato = queue_peek(cola_susp_ready); 

    // Buscar el de mayor prioridad
    while(!queue_is_empty(cola_susp_ready)){
        t_pcb* p = queue_pop(cola_susp_ready);
        if(p->prioridad < candidato->prioridad){
            candidato = p;
        }
        queue_push(temp_q, p);
    }
    
    // Restaurar cola
    while(!queue_is_empty(temp_q)){
        queue_push(cola_susp_ready, queue_pop(temp_q));
    }
    queue_destroy(temp_q);

    // Usa mutex_operacion_compactable (no mutex_pedido_km): esta espera puede
    // terminar disparando una compactacion, que depende de que otras CPUs
    // (en medio de un STDOUT, STDIN, etc) completen su propio pedido a KM para
    // liberarse. Si esta espera tuviera agarrado el mutex que esas CPUs
    // necesitan para mandar SU pedido, nunca lo van a poder mandar -> deadlock.
    pthread_mutex_lock(&mutex_operacion_compactable);
    t_paquete* pedido = crear_paquete();
    pedido->codigo_operacion = DESSUSPENDER_PROCESO;
    agregar_a_paquete(pedido, &(candidato->pid), sizeof(uint32_t));
    enviar_paquete(pedido, socket_kernel_memory);
    eliminar_paquete(pedido);

    sem_wait_ei(&sem_resultado_susp);
    int resp_cod = resultado_susp_cod;
    pthread_mutex_unlock(&mutex_operacion_compactable);

    if (resp_cod == PROCESO_DESSUSPENDIDO) {
        // Remover candidato de la cola
        t_queue* q2 = queue_create();
        while(!queue_is_empty(cola_susp_ready)){
            t_pcb* p = queue_pop(cola_susp_ready);
            if(p->pid != candidato->pid) queue_push(q2, p);
        }
        while(!queue_is_empty(q2)){
            queue_push(cola_susp_ready, queue_pop(q2));
        }
        queue_destroy(q2);

        candidato->estado = READY;
        agregar_a_ready(candidato);
        log_info(logger, "## (%d) Pasa del estado SUSP_READY al estado READY", candidato->pid);
    } else {
        log_warning(logger, "## (%d) No hay espacio suficiente para des-suspender.", candidato->pid);
    }
    
    pthread_mutex_unlock(&mutex_susp_ready);
}

int main(int argc, char* argv[]){
    if (argc < 3) {
        printf("ERROR: Faltan parametros.\n");
        printf("Uso correcto: %s [Archivo Config] [Path Proceso Inicial]\n", argv[0]);
        return EXIT_FAILURE;
    }

    path_proceso_inicial = argv[2];
    obtener_config(argv[1]);

    logger = log_create("kernel.log", "KERNEL", true, log_level);
    log_info(logger, "Path del proceso inicial seteado en: %s", path_proceso_inicial);

    socket_servidor = iniciar_servidor(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return EXIT_FAILURE;
    }

    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    verificar_conexion(socket_kernel_memory);
    log_info(logger, "## Conectado a Kernel Memory");

    lista_modulos_io = list_create();
    pthread_mutex_init(&mutex_lista_io, NULL);

    lista_procesos_finalizados = list_create();

    // inicializar lista de PCBs
    lista_todos_pcb = list_create();
    pthread_mutex_init(&mutex_lista_todos_pcb, NULL);

    // Los mutex NO se pre-crean por configuracion: segun el enunciado (y confirmado
    // por la catedra durante la defensa) no deberian existir hasta que un proceso
    // ejecute MUTEX_CREATE. lista_mutexes arranca vacia; crear_mutex_si_no_existe()
    // es el unico lugar que agrega mutex, disparado por esa syscall.
    lista_mutexes = list_create();
    pthread_mutex_init(&mutex_lista_mutexes, NULL);

    cola_new = queue_create();
    cola_susp_ready = queue_create();  // <-- NUEVO
    cola_susp_block = queue_create();  // <-- NUEVO

    cpus_conectadas = list_create();
    pthread_mutex_init(&mutex_cpus, NULL);
    pthread_mutex_init(&mutex_new, NULL);
    pthread_mutex_init(&mutex_susp_ready, NULL); // <-- NUEVO
    pthread_mutex_init(&mutex_susp_block, NULL); // <-- NUEVO
    
    sem_init(&sem_cpus_libres, 0, 0);
    sem_init(&sem_procesos_en_new, 0, 0);

    inicializar_colas_ready();

    pthread_t hilo_memoria;
    pthread_create(&hilo_memoria, NULL, hilo_escucha_memoria, NULL);
    pthread_detach(hilo_memoria);

    pthread_t hilo_largo_plazo;
    pthread_create(&hilo_largo_plazo, NULL, hilo_planificador_largo_plazo, NULL);
    pthread_detach(hilo_largo_plazo);
    
    pthread_t hilo_corto;
    pthread_create(&hilo_corto, NULL, hilo_planificador_corto_plazo, NULL);
    pthread_detach(hilo_corto);

    crear_proceso_inicial(path_proceso_inicial);
    escuchar_conexiones();

    return 0;
}

t_io_modulo* buscar_modulo_io(char* nombre) {
    pthread_mutex_lock(&mutex_lista_io);
    t_io_modulo* resultado = NULL;
    for (int i = 0; i < list_size(lista_modulos_io); i++) {
        t_io_modulo* mod = list_get(lista_modulos_io, i);
        if (strcmp(mod->nombre, nombre) == 0) {
            resultado = mod;
            break;
        }
    }
    if (resultado == NULL) {
        for (int i = 0; i < list_size(lista_modulos_io); i++) {
            t_io_modulo* mod = list_get(lista_modulos_io, i);
            if (strstr(mod->nombre, nombre) != NULL) {
                resultado = mod;
                break;
            }
        }
    }
    pthread_mutex_unlock(&mutex_lista_io);
    return resultado;
}

void* hilo_escucha_io(void* arg) {
    t_io_modulo* mod = (t_io_modulo*)arg;

    while (1) {
        sem_wait_ei(&mod->semaforo);

        pthread_mutex_lock(&mod->mutex);
        t_io_pedido* pedido = queue_pop(mod->cola);
        mod->pcb_actual = pedido->pcb;
        pthread_mutex_unlock(&mod->mutex);

        int pid = (int)pedido->pcb->pid;
        bool es_stdin = strcmp(pedido->tipo, "STDIN") == 0;
        uint32_t dir_logica_stdin = pedido->dir_logica;
        int tam_stdin = pedido->param_int;

        send(mod->socket, &pid, sizeof(int), 0);
        int op_len = strlen(pedido->tipo) + 1;
        send(mod->socket, &op_len, sizeof(int), 0);
        send(mod->socket, pedido->tipo, op_len, 0);

        if (strcmp(pedido->tipo, "SLEEP") == 0) {
            send(mod->socket, &pedido->param_int, sizeof(int), 0);
        } else if (es_stdin) {
            send(mod->socket, &pedido->param_int, sizeof(int), 0);
        } else if (strcmp(pedido->tipo, "STDOUT") == 0) {
            if (pedido->param_str != NULL) {
                send(mod->socket, &pedido->param_int, sizeof(int), 0);
                send(mod->socket, pedido->param_str, pedido->param_int, 0);
                free(pedido->param_str);
            } else {
                int cero = 0;
                send(mod->socket, &cero, sizeof(int), 0);
            }
        }
        free(pedido);

        // Para STDIN, IO manda los caracteres leidos (tam_stdin bytes crudos, sin
        // longitud ni op-code) ANTES de la confirmacion final de "fin de IO".
        void* datos_stdin = NULL;
        if (es_stdin && tam_stdin > 0) {
            datos_stdin = malloc(tam_stdin);
            if (recv(mod->socket, datos_stdin, tam_stdin, MSG_WAITALL) <= 0) {
                log_error(logger, "## IO '%s' se desconecto", mod->nombre);
                free(datos_stdin);
                break;
            }
        }

        int resultado = recibir_operacion(mod->socket);
        if (resultado <= 0) {
            log_error(logger, "## IO '%s' se desconecto", mod->nombre);
            free(datos_stdin);
            break;
        }

        log_info(logger, "## IO '%s' termino su tarea", mod->nombre);

        if (datos_stdin != NULL) {
            // Escribir lo leido por STDIN en Kernel Memory antes de liberar al proceso.
            pthread_mutex_lock(&mutex_pedido_km);
            t_paquete* pedido_km = crear_paquete();
            pedido_km->codigo_operacion = ESCRIBIR_MEMORIA;
            uint32_t pid_u32 = (uint32_t)pid;
            uint32_t tam_u32 = (uint32_t)tam_stdin;
            agregar_a_paquete(pedido_km, &pid_u32, sizeof(uint32_t));
            agregar_a_paquete(pedido_km, &dir_logica_stdin, sizeof(uint32_t));
            agregar_a_paquete(pedido_km, &tam_u32, sizeof(uint32_t));
            agregar_a_paquete(pedido_km, datos_stdin, tam_stdin);
            enviar_paquete(pedido_km, socket_kernel_memory);
            eliminar_paquete(pedido_km);

            sem_wait_ei(&sem_resultado_km);
            if (!resultado_pedido_km) {
                log_error(logger, "(%d) STDIN: no se pudo escribir en memoria (dir=%u tam=%d)",
                          pid, dir_logica_stdin, tam_stdin);
            }
            pthread_mutex_unlock(&mutex_pedido_km);
            free(datos_stdin);
        }

        pthread_mutex_lock(&mod->mutex);
        t_pcb* terminado = mod->pcb_actual;
        mod->pcb_actual = NULL;
        if (!queue_is_empty(mod->cola)) {
            sem_post(&mod->semaforo);
        }
        pthread_mutex_unlock(&mod->mutex);

        if (terminado != NULL) {
            if (terminado->estado == SUSP_BLOCK) {
                pthread_mutex_lock(&mutex_susp_block);
                t_queue* temp_q = queue_create();
                while(!queue_is_empty(cola_susp_block)){
                    t_pcb* p = queue_pop(cola_susp_block);
                    if(p->pid != terminado->pid) queue_push(temp_q, p);
                }
                while(!queue_is_empty(temp_q)){
                    queue_push(cola_susp_block, queue_pop(temp_q));
                }
                queue_destroy(temp_q);
                pthread_mutex_unlock(&mutex_susp_block);

                terminado->estado = SUSP_READY;

                pthread_mutex_lock(&mutex_susp_ready);
                queue_push(cola_susp_ready, terminado);
                pthread_mutex_unlock(&mutex_susp_ready);

                log_info(logger, "## (%d) finalizó IO y pasa a SUSP. READY", terminado->pid);
                intentar_desuspender_procesos();
            } else {
                terminado->estado = READY;
                agregar_a_ready(terminado);
                log_info(logger, "## (%d) finalizó IO y pasa a READY", terminado->pid);
            }
        }
    }
    return NULL;
}

void registrar_modulo_io(int socket, char* nombre) {
    t_io_modulo* mod = malloc(sizeof(t_io_modulo));
    strncpy(mod->nombre, nombre, sizeof(mod->nombre) - 1);
    mod->nombre[sizeof(mod->nombre) - 1] = '\0';
    mod->socket = socket;
    mod->cola = queue_create();
    pthread_mutex_init(&mod->mutex, NULL);
    sem_init(&mod->semaforo, 0, 0);  
    mod->pcb_actual = NULL;

    pthread_mutex_lock(&mutex_lista_io);
    list_add(lista_modulos_io, mod);
    pthread_mutex_unlock(&mutex_lista_io);

    log_info(logger, "## IO '%s' registrado (socket %d)", nombre, socket);

    pthread_t hilo;
    pthread_create(&hilo, NULL, hilo_escucha_io, mod);
    pthread_detach(hilo);
}

t_pcb* buscar_pcb_por_pid(uint32_t pid) {
    pthread_mutex_lock(&mutex_lista_todos_pcb);
    t_pcb* resultado = NULL;
    for (int i = 0; i < list_size(lista_todos_pcb); i++) {
        t_pcb* p = list_get(lista_todos_pcb, i);
        if (p->pid == pid) { resultado = p; break; }
    }
    pthread_mutex_unlock(&mutex_lista_todos_pcb);
    return resultado;
}

t_mutex_simulado* buscar_mutex(const char* nombre) {
    pthread_mutex_lock(&mutex_lista_mutexes);
    t_mutex_simulado* resultado = NULL;
    for (int i = 0; i < list_size(lista_mutexes); i++) {
        t_mutex_simulado* m = list_get(lista_mutexes, i);
        if (strcmp(m->nombre, nombre) == 0) { resultado = m; break; }
    }
    pthread_mutex_unlock(&mutex_lista_mutexes);
    return resultado;
}

// crea el mutex si todavia no existe (para la syscall MUTEX_CREATE); no hace nada si ya esta
void crear_mutex_si_no_existe(const char* nombre) {
    pthread_mutex_lock(&mutex_lista_mutexes);
    for (int i = 0; i < list_size(lista_mutexes); i++) {
        t_mutex_simulado* existente = list_get(lista_mutexes, i);
        if (strcmp(existente->nombre, nombre) == 0) {
            pthread_mutex_unlock(&mutex_lista_mutexes);
            return;
        }
    }

    t_mutex_simulado* m = malloc(sizeof(t_mutex_simulado));
    strncpy(m->nombre, nombre, sizeof(m->nombre) - 1);
    m->nombre[sizeof(m->nombre) - 1] = '\0';
    m->libre           = true;
    m->pid_owner       = 0;
    m->cola_bloqueados = queue_create();
    pthread_mutex_init(&m->mutex_interno, NULL);
    list_add(lista_mutexes, m);
    pthread_mutex_unlock(&mutex_lista_mutexes);

    log_info(logger, "## Mutex '%s' creado dinamicamente", nombre);
}

// un proceso quiere tomar el mutex
// si está libre: lo toma y sigue en EXEC → le respondemos OK a la CPU
// si está ocupado: pasa a BLOCK y se encola en la cola del mutex
void manejar_mutex_lock(int socket_cpu, uint32_t pid, char* nombre_mutex) {
    t_mutex_simulado* m = buscar_mutex(nombre_mutex);
    if (m == NULL) {
        log_error(logger, "(%d) MUTEX_LOCK: mutex '%s' no existe (falta MUTEX_CREATE)", pid, nombre_mutex);
        int err = -1;
        send(socket_cpu, &err, sizeof(int), 0);
        return;
    }

    pthread_mutex_lock(&m->mutex_interno);

    if (m->libre) {
        m->libre     = false;
        m->pid_owner = pid;
        m->prioridad_original_owner = -1;
        pthread_mutex_unlock(&m->mutex_interno);
        log_info(logger, "## (%d) Toma el Mutex %s", pid, nombre_mutex);
        int ok = 1;
        send(socket_cpu, &ok, sizeof(int), 0);
    } else {
        t_pcb* pcb = buscar_pcb_por_pid(pid);
        if (pcb == NULL) {
            pthread_mutex_unlock(&m->mutex_interno);
            int err = -1;
            send(socket_cpu, &err, sizeof(int), 0);
            return;
        }
        pcb->estado = BLOCK;
        pcb->generacion_bloqueo++; // no es un bloqueo de IO: invalida cualquier monitor de suspension viejo

        queue_push(m->cola_bloqueados, pcb);
        pthread_mutex_unlock(&m->mutex_interno);
        liberar_cpu_por_socket(socket_cpu);
        log_info(logger, "(%d) MUTEX_LOCK '%s': ocupado por (%d), proceso pasa a BLOCK",
                 pid, nombre_mutex, m->pid_owner);
        heredar_prioridad(m, pid);
        int bloqueado = 0;
        send(socket_cpu, &bloqueado, sizeof(int), 0);
    }
}

void manejar_mutex_unlock(int socket_cpu, uint32_t pid, char* nombre_mutex) {
    t_mutex_simulado* m = buscar_mutex(nombre_mutex);
    if (m == NULL) {
        log_error(logger, "(%d) MUTEX_UNLOCK: mutex '%s' no existe (falta MUTEX_CREATE)", pid, nombre_mutex);
        int err = -1;
        send(socket_cpu, &err, sizeof(int), 0);
        return;
    }

    pthread_mutex_lock(&m->mutex_interno);

    if (m->pid_owner != pid) {
        // no debería pasar, pero lo manejamos igual
        log_warning(logger, "(%d) MUTEX_UNLOCK '%s': este proceso no lo tiene tomado (owner=%d)",
                    pid, nombre_mutex, m->pid_owner);
        pthread_mutex_unlock(&m->mutex_interno);
        int ok = 1;
        send(socket_cpu, &ok, sizeof(int), 0);
        return;
    }

    pthread_mutex_unlock(&m->mutex_interno);

    // restaurar_prioridad toma mutex_interno por su cuenta (igual que heredar_prioridad
    // en manejar_mutex_lock); si lo llamamos mientras seguimos con el lock tomado de
    // arriba, se autobloquea (no es recursivo) y el UNLOCK nunca contesta.
    restaurar_prioridad(m);

    pthread_mutex_lock(&m->mutex_interno);

    if (!queue_is_empty(m->cola_bloqueados)) {
        t_pcb* siguiente = queue_pop(m->cola_bloqueados);
        m->libre = false;
        m->pid_owner = siguiente->pid;
        m->prioridad_original_owner = -1;
        pthread_mutex_unlock(&m->mutex_interno);

        siguiente->estado = READY;
        agregar_a_ready(siguiente);
        log_info(logger, "## (%d) Libera el Mutex %s", pid, nombre_mutex);
        log_info(logger, "## (%d) Pasa del estado BLOCK al estado READY", siguiente->pid);
    } else {
        m->libre     = true;
        m->pid_owner = 0;
        m->prioridad_original_owner = -1;
        pthread_mutex_unlock(&m->mutex_interno);
        log_info(logger, "## (%d) Libera el Mutex %s", pid, nombre_mutex);
    }

    int ok = 1;
    send(socket_cpu, &ok, sizeof(int), 0);
}

void devolver_proceso_a_cpu(int socket_cpu, uint32_t pid) {
    t_pcb* pcb = buscar_pcb_por_pid(pid);
    if (pcb == NULL) return;

    pthread_mutex_lock(&mutex_cpus);
    t_cpu* cpu = NULL;
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* c = list_get(cpus_conectadas, i);
        if (c->socket == socket_cpu) {
            cpu = c;
            break;
        }
    }
    pthread_mutex_unlock(&mutex_cpus);

    if (cpu == NULL) return;
    if (pcb->estado != EXEC)
    return;
    enviar_pcb_a_cpu(cpu, pcb);
}

void liberar_cpu_por_socket(int socket_cpu) {
    pthread_mutex_lock(&mutex_cpus);
    for (int i = 0; i < list_size(cpus_conectadas); i++) {
        t_cpu* cpu = list_get(cpus_conectadas, i);
        if (cpu->socket == socket_cpu) {
            cpu->libre = true;
            break;
        }
    }
    pthread_mutex_unlock(&mutex_cpus);
    sem_post(&sem_cpus_libres);
}

void manejar_op_cpu(int socket, int op_code) {
    if (op_code == MUTEX_LOCK || op_code == MUTEX_UNLOCK) {
        t_list* datos    = recibir_paquete(socket);
        uint32_t pid     = *(uint32_t*) list_get(datos, 0);
        char* nombre     = (char*)      list_get(datos, 1);

        if (op_code == MUTEX_LOCK)
            manejar_mutex_lock(socket, pid, nombre);
        else
            manejar_mutex_unlock(socket, pid, nombre);

        list_destroy_and_destroy_elements(datos, free);

    } else if (op_code == SYSCALL) {
        t_list* datos = recibir_paquete(socket);
        uint32_t pid = *(uint32_t*) list_get(datos, 0);
        char* syscall = (char*) list_get(datos, 1);

        log_info(logger, "## (%d) - Solicitó syscall: %s", pid, syscall);

        if (strcmp(syscall, "INIT_PROC") == 0) {
            char* path = (char*) list_get(datos, 2);
            int prioridad = *(int*) list_get(datos, 3);
            log_info(logger, "(%d) Creando nuevo proceso: %s con prioridad %d", pid, path, prioridad);
            crear_nuevo_proceso(path, prioridad);
            devolver_proceso_a_cpu(socket, pid);

        } else if (strcmp(syscall, "EXIT") == 0) {
            t_pcb* pcb = buscar_pcb_por_pid(pid);
            if (pcb != NULL) finalizar_proceso(pcb, "EXIT");

        } else if (strcmp(syscall, "SLEEP") == 0) {
            int tiempo_ms = *(int*) list_get(datos, 2);
            t_io_pedido* pedido = malloc(sizeof(t_io_pedido));
            strncpy(pedido->tipo, "SLEEP", sizeof(pedido->tipo));
            pedido->param_int = tiempo_ms;
            pedido->param_str = NULL;
            t_pcb* pcb_sleep = buscar_pcb_por_pid(pid);
            bloqueado_por_irse_a_io(pcb_sleep, "SLEEP", pedido);
            liberar_cpu_por_socket(socket);
            log_info(logger, "## (%d) - SLEEP %d ms: proceso bloqueado", pid, tiempo_ms);

        } else if (strcmp(syscall, "STDOUT") == 0) {
            uint32_t dir_logica = *(uint32_t*) list_get(datos, 2);
            uint32_t tam        = *(uint32_t*) list_get(datos, 3);

            // Pedirle a Kernel Memory el contenido a imprimir antes de mandarlo a IO:
            // el Kernel Scheduler oficia de intermediario entre STDOUT y Kernel Memory.
            pthread_mutex_lock(&mutex_pedido_km);
            t_paquete* pedido_km = crear_paquete();
            pedido_km->codigo_operacion = LEER_MEMORIA;
            agregar_a_paquete(pedido_km, &pid, sizeof(uint32_t));
            agregar_a_paquete(pedido_km, &dir_logica, sizeof(uint32_t));
            agregar_a_paquete(pedido_km, &tam, sizeof(uint32_t));
            enviar_paquete(pedido_km, socket_kernel_memory);
            eliminar_paquete(pedido_km);

            sem_wait_ei(&sem_resultado_lectura_mem);
            int ok_lectura = resultado_lectura_mem_ok;
            void* bytes_leidos = resultado_lectura_mem_bytes;
            resultado_lectura_mem_bytes = NULL;
            pthread_mutex_unlock(&mutex_pedido_km);

            t_io_pedido* pedido = malloc(sizeof(t_io_pedido));
            strncpy(pedido->tipo, "STDOUT", sizeof(pedido->tipo));
            pedido->dir_logica = dir_logica;
            if (ok_lectura) {
                pedido->param_int = (int)tam;
                pedido->param_str = bytes_leidos; // hilo_escucha_io lo libera despues de enviarlo
            } else {
                log_error(logger, "(%d) STDOUT: no se pudo leer memoria (dir=%u tam=%u)", pid, dir_logica, tam);
                pedido->param_int = 0;
                pedido->param_str = NULL;
            }
            t_pcb* pcb_stdout = buscar_pcb_por_pid(pid);
            bloqueado_por_irse_a_io(pcb_stdout, "STDOUT", pedido);
            liberar_cpu_por_socket(socket);
            log_info(logger, "## (%d) - STDOUT dir=%u tam=%u: proceso bloqueado", pid, dir_logica, tam);

        } else if (strcmp(syscall, "STDIN") == 0) {
            uint32_t dir_logica = *(uint32_t*) list_get(datos, 2);
            uint32_t tam        = *(uint32_t*) list_get(datos, 3);
            t_io_pedido* pedido = malloc(sizeof(t_io_pedido));
            strncpy(pedido->tipo, "STDIN", sizeof(pedido->tipo));
            pedido->param_int = (int)tam;
            pedido->param_str = NULL;
            pedido->dir_logica = dir_logica;
            t_pcb* pcb_stdin = buscar_pcb_por_pid(pid);
            bloqueado_por_irse_a_io(pcb_stdin, "STDIN", pedido);
            liberar_cpu_por_socket(socket);
            log_info(logger, "## (%d) - STDIN dir=%u tam=%u: proceso bloqueado", pid, dir_logica, tam);

        } else if (strcmp(syscall, "MEM_ALLOC") == 0) {
            int id_seg = *(int*) list_get(datos, 2);
            uint32_t tam = *(uint32_t*) list_get(datos, 3);

            pthread_mutex_lock(&mutex_operacion_compactable);
            socket_cpu_en_mem_alloc = socket; // identificar esta CPU durante compactacion

            t_paquete* pedido = crear_paquete();
            pedido->codigo_operacion = CREAR_SEGMENTO;
            agregar_a_paquete(pedido, &pid, sizeof(uint32_t));
            agregar_a_paquete(pedido, &id_seg, sizeof(int));
            agregar_a_paquete(pedido, &tam, sizeof(uint32_t));
            enviar_paquete(pedido, socket_kernel_memory);
            eliminar_paquete(pedido);

            sem_wait_ei(&sem_resultado_mem_alloc);
            int resultado = resultado_mem_alloc;

            socket_cpu_en_mem_alloc = -1;
            pthread_mutex_unlock(&mutex_operacion_compactable);

            if (resultado == 0) {
                log_info(logger, "(%d) Segmento %d creado", pid, id_seg);
                devolver_proceso_a_cpu(socket, pid);
            } else if (resultado == -3) {
                // Sin memoria en todo el sistema: KM ya registro el segmento como
                // pendiente. El proceso pasa a SUSP_READY y se reintenta (vía
                // intentar_desuspender_procesos) cuando algo libere memoria.
                log_info(logger, "(%d) Sin memoria para el segmento %d, pasa a SUSP_READY", pid, id_seg);
                liberar_cpu_por_socket(socket);
                t_pcb* pcb_sin_memoria = buscar_pcb_por_pid(pid);
                if (pcb_sin_memoria != NULL) {
                    pcb_sin_memoria->estado = SUSP_READY;
                    pthread_mutex_lock(&mutex_susp_ready);
                    queue_push(cola_susp_ready, pcb_sin_memoria);
                    pthread_mutex_unlock(&mutex_susp_ready);
                }
            } else {
                log_error(logger, "(%d) No se pudo crear el segmento %d", pid, id_seg);
                devolver_proceso_a_cpu(socket, pid);
            }

        } else if (strcmp(syscall, "MEM_FREE") == 0) {
            int id_seg = *(int*) list_get(datos, 2);

            pthread_mutex_lock(&mutex_pedido_km);
            // Identificar esta CPU igual que en MEM_ALLOC: si ELIMINAR_SEGMENTO o el
            // intentar_desuspender_procesos() de abajo terminan disparando una
            // compactacion, esta CPU no tiene que desalojarse (ya esta "off", esperando
            // la respuesta de su propio SYSCALL) - sino, con 1 sola CPU conectada, el
            // loop de espera de la compactacion espera a que se libere una CPU que
            // nunca se va a liberar mientras siga bloqueada en este mismo pedido: deadlock.
            socket_cpu_en_mem_alloc = socket;

            t_paquete* pedido = crear_paquete();
            pedido->codigo_operacion = ELIMINAR_SEGMENTO;
            agregar_a_paquete(pedido, &pid, sizeof(uint32_t));
            agregar_a_paquete(pedido, &id_seg, sizeof(int));
            enviar_paquete(pedido, socket_kernel_memory);
            eliminar_paquete(pedido);

            sem_wait_ei(&sem_resultado_km);
            pthread_mutex_unlock(&mutex_pedido_km);

            log_info(logger, "(%d) Segmento %d eliminado", pid, id_seg);

            // Disparar des-suspension al liberar memoria (puede disparar otra
            // compactacion; seguimos excluidos con el mismo socket de arriba)
            intentar_desuspender_procesos();

            socket_cpu_en_mem_alloc = -1;
            devolver_proceso_a_cpu(socket, pid);

        } else if (strcmp(syscall, "MUTEX_CREATE") == 0) {
            char* nombre_mutex = (char*) list_get(datos, 2);
            crear_mutex_si_no_existe(nombre_mutex);
            log_info(logger, "(%d) Mutex '%s' creado", pid, nombre_mutex);
            // no bloquea al proceso: la CPU no espera respuesta para esta syscall

        } else {
            log_warning(logger, "(%d) Syscall desconocida: %s", pid, syscall);
        }

        list_destroy_and_destroy_elements(datos, free);

    } else if (op_code == SEG_FAULT) {
        t_list* datos = recibir_paquete(socket);
        uint32_t pid = *(uint32_t*) list_get(datos, 0);
        list_destroy_and_destroy_elements(datos, free);

        t_pcb* pcb = buscar_pcb_por_pid(pid);
        if (pcb == NULL) {
            log_warning(logger, "(%d) SEG_FAULT: PCB no encontrado", pid);
            return;
        }
        recibir_pcb_de_cpu(pcb, SEG_FAULT);

    } else if (op_code == FIN_PROCESO || op_code == INTERRUPCION) {
        t_list* datos = recibir_paquete(socket);
        uint32_t pid = *(uint32_t*) list_get(datos, 0);
        list_destroy_and_destroy_elements(datos, free);

        t_pcb* pcb = buscar_pcb_por_pid(pid);
        if (pcb == NULL) {
            log_warning(logger, "(%d) PCB no encontrado para FIN_PROCESO/INTERRUPCION", pid);
            return;
        }
        recibir_pcb_de_cpu(pcb, op_code);

    } else {
        log_warning(logger, "## Operacion desconocida desde CPU: %d", op_code);
    }
}

void heredar_prioridad(t_mutex_simulado* mutex, uint32_t pid_bloqueado) {
    t_pcb* pcb_bloqueado = buscar_pcb_por_pid(pid_bloqueado);
    t_pcb* pcb_owner = buscar_pcb_por_pid(mutex->pid_owner);

    if (pcb_bloqueado == NULL || pcb_owner == NULL) return;

    int prioridad_max_bloqueados = pcb_bloqueado->prioridad;
    
    pthread_mutex_lock(&mutex->mutex_interno);
    t_queue* cola_temp = queue_create();
    while (!queue_is_empty(mutex->cola_bloqueados)) {
        t_pcb* p = queue_pop(mutex->cola_bloqueados);
        if (p->prioridad < prioridad_max_bloqueados) {
            prioridad_max_bloqueados = p->prioridad;
        }
        queue_push(cola_temp, p);
    }
    while (!queue_is_empty(cola_temp)) {
        queue_push(mutex->cola_bloqueados, queue_pop(cola_temp));
    }
    queue_destroy(cola_temp);
    pthread_mutex_unlock(&mutex->mutex_interno);

    if (prioridad_max_bloqueados < pcb_owner->prioridad) {
        if (mutex->prioridad_original_owner == -1) {
            mutex->prioridad_original_owner = pcb_owner->prioridad;
        }
        log_info(logger, "## %d Cambio de prioridad: %d - %d",
                 mutex->pid_owner, pcb_owner->prioridad, prioridad_max_bloqueados);
        reubicar_en_cola(pcb_owner, prioridad_max_bloqueados);
    }
}

void restaurar_prioridad(t_mutex_simulado* mutex) {
    if (mutex->prioridad_original_owner == -1) return;
    
    t_pcb* pcb_owner = buscar_pcb_por_pid(mutex->pid_owner);
    if (pcb_owner == NULL) return;

    int prioridad_max_esperando = 999;
    
    pthread_mutex_lock(&mutex->mutex_interno);
    t_queue* cola_temp = queue_create();
    while (!queue_is_empty(mutex->cola_bloqueados)) {
        t_pcb* p = queue_pop(mutex->cola_bloqueados);
        if (p->prioridad < prioridad_max_esperando) {
            prioridad_max_esperando = p->prioridad;
        }
        queue_push(cola_temp, p);
    }
    while (!queue_is_empty(cola_temp)) {
        queue_push(mutex->cola_bloqueados, queue_pop(cola_temp));
    }
    queue_destroy(cola_temp);
    pthread_mutex_unlock(&mutex->mutex_interno);

    if (prioridad_max_esperando < pcb_owner->prioridad) return; 

    int prioridad_original = mutex->prioridad_original_owner;
    int prioridad_actual = pcb_owner->prioridad;

    if (prioridad_actual != prioridad_original) {
        log_info(logger, "## %d Cambio de prioridad: %d - %d",
                 mutex->pid_owner, prioridad_actual, prioridad_original);
        pcb_owner->prioridad = prioridad_original;
        reubicar_en_cola(pcb_owner, prioridad_original);
    }
    mutex->prioridad_original_owner = -1;
}

void finalizar_proceso(t_pcb* pcb, char* motivo) {
    log_info(logger, "## (%d) finalizó su ejecución con motivo de %s", pcb->pid, motivo);
    registrar_fin_proceso(pcb->pid, motivo);
    
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = FIN_PROCESO;
    agregar_a_paquete(paquete, &(pcb->pid), sizeof(uint32_t));
    pthread_mutex_lock(&mutex_pedido_km);
    enviar_paquete(paquete, socket_kernel_memory);
    pthread_mutex_unlock(&mutex_pedido_km);
    eliminar_paquete(paquete);

    pthread_mutex_lock(&mutex_lista_todos_pcb);
    list_remove_element(lista_todos_pcb, pcb);
    pthread_mutex_unlock(&mutex_lista_todos_pcb);
    free(pcb);

    // <-- NUEVO: Disparar des-suspension al liberar estructuras y memoria del proceso
    intentar_desuspender_procesos();
}

void bloqueado_por_irse_a_io(t_pcb* pcb, char* nombre_io, t_io_pedido* pedido) {
    pcb->estado = BLOCK;
    pcb->generacion_bloqueo++;
    pedido->pcb = pcb;
    log_info(logger, "## (%d) Pasa del estado EXEC al estado BLOCK", pcb->pid);

    // Lanzar el hilo que controla el timeout de suspension, atado a esta generacion
    // de bloqueo puntual (ver comentario en hilo_monitor_suspension).
    t_susp_args* args = malloc(sizeof(t_susp_args));
    args->pid = pcb->pid;
    args->generacion_bloqueo = pcb->generacion_bloqueo;
    pthread_t monitor_thread;
    pthread_create(&monitor_thread, NULL, hilo_monitor_suspension, args);
    pthread_detach(monitor_thread);

    t_io_modulo* mod = buscar_modulo_io(nombre_io);
    if (mod == NULL) {
        log_error(logger, "## IO '%s' no esta conectado", nombre_io);
        return;
    }

    pthread_mutex_lock(&mod->mutex);
    queue_push(mod->cola, pedido);
    if (mod->pcb_actual == NULL) {
        sem_post(&mod->semaforo);
    }
    pthread_mutex_unlock(&mod->mutex);
}