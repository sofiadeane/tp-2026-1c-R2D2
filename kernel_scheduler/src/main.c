#include <scheduler.h>
#include <stdlib.h> // Para EXIT_FAILURE
#include <stdio.h>
#include <commons/collections/queue.h>
#include <pthread.h>
#include <semaphore.h>
#include <commons/collections/dictionary.h>

// para levantar el modulo haces make y despues le pasas "./bin/kernel_scheduler ./src/scheduler.config /home/utnso/plug-n-pray-pruebas/proceso_cero.txt"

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
t_queue* cola_ready;

pthread_mutex_t mutex_new;
pthread_mutex_t mutex_ready;
sem_t sem_procesos_en_new;


sem_t sem_procesos_en_ready;

char* algoritmo_planificacion; // "FIFO" o "RR"
int rr_quantum;

t_cpu* obtener_proxima_cpu_libre();

void enviar_pcb_a_cpu(t_cpu* cpu, t_pcb* pcb);

void iniciar_hilo_quantum(t_pcb* pcb, t_cpu* cpu);

void* controlador_quantum(void* arg);

void enviar_interrupcion(int socket_cpu);

bool proceso_sigue_en_ejecucion(int pid){
    return true; 
}

//para io
t_list* lista_modulos_io;       // lista de t_io_modulo*
pthread_mutex_t mutex_lista_io; 
/*
void obtener_config(){
    config = config_create("src/scheduler.config");

    if (config == NULL) {
        printf("ERROR: No se pudo encontrar o leer el archivo de configuracion.\n");
        exit(EXIT_FAILURE); 
    }

    puerto_escucha = config_get_string_value(config,"PUERTO_ESCUCHA");
    log_level=log_level_from_string(config_get_string_value(config,"LOG_LEVEL"));
    ip_kernel_memory = config_get_string_value(config,"IP_KERNEL_MEMORY");
    puerto_kernel_memory = config_get_string_value(config,"PUERTO_KERNEL_MEMORY");
}
*/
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
}

void bsod() {
    log_error(logger, "BLUE SCREEN OF DEATH (BSOD): Corrupcion de memoria detectada. Finalizando sistema.");
    // Falta liberar memoria de colas y cerrar sockets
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
        sem_wait(&sem_procesos_en_new);

        pthread_mutex_lock(&mutex_new);
        t_pcb* pcb = queue_pop(cola_new);
        pthread_mutex_unlock(&mutex_new);

        pcb->estado = READY;

        pthread_mutex_lock(&mutex_ready);
        queue_push(cola_ready, pcb);
        pthread_mutex_unlock(&mutex_ready);

        log_info(logger, "## (%d) Pasa del estado NEW al estado READY", pcb->pid);

        sem_post(&sem_procesos_en_ready);
    }
    return NULL;
}

void* hilo_planificador_corto_plazo(void* arg) {
    while (1) {
        sem_wait(&sem_procesos_en_ready);
        sem_wait(&sem_cpus_libres);

        pthread_mutex_lock(&mutex_ready);

        t_pcb* pcb_a_ejecutar = NULL;
        
        if (strcmp(algoritmo_planificacion, "FIFO") == 0) {
            pcb_a_ejecutar = queue_pop(cola_ready);
        } else if (strcmp(algoritmo_planificacion, "RR") == 0) {
            pcb_a_ejecutar = queue_pop(cola_ready);
        }
        
        pthread_mutex_unlock(&mutex_ready);

        if(pcb_a_ejecutar == NULL){
            sem_post(&sem_procesos_en_ready);
            sem_post(&sem_cpus_libres);
            continue;
        }


        pcb_a_ejecutar->estado = EXEC;
        pcb_a_ejecutar->tiempo_inicio_exec = time(NULL);
        log_info(logger, "## (%d) Pasa del estado READY al estado EXEC", pcb_a_ejecutar->pid);


        t_cpu* cpu_libre = obtener_proxima_cpu_libre(); 
        pcb_a_ejecutar->socket_cpu_asignada = cpu_libre->socket;
        

        enviar_pcb_a_cpu(cpu_libre, pcb_a_ejecutar);


        if (strcmp(algoritmo_planificacion, "RR") == 0) {
            iniciar_hilo_quantum(pcb_a_ejecutar, cpu_libre);
        }
    }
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
    pcb_inicial->estado = NEW;

    log_info(logger, "## (%d) Se crea el proceso - Estado: NEW", pcb_inicial->pid);

    pthread_mutex_lock(&mutex_new);
    queue_push(cola_new, pcb_inicial);
    pthread_mutex_unlock(&mutex_new);

    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = INICIAR_PROCESO;
    
    agregar_a_paquete(paquete, &(pcb_inicial->pid), sizeof(uint32_t));
    agregar_a_paquete(paquete, path, strlen(path) + 1);
    
    enviar_paquete(paquete, socket_kernel_memory);
    eliminar_paquete(paquete);

    sem_post(&sem_procesos_en_new); 
}
void* controlador_quantum(void* arg) {
    t_quantum_args* args = (t_quantum_args*)arg;
    
    usleep(rr_quantum * 1000);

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
    args->cpu_socket = cpu->socket;
    
    pthread_create(&thread_quantum, NULL, controlador_quantum, (void*)args);
    pthread_detach(thread_quantum);
}


void enviar_interrupcion(int socket_cpu) {
    op_code codigo = INTERRUPCION;
    send(socket_cpu, &codigo, sizeof(op_code), 0);
}

void desalojo_por_compactacion(t_pcb* pcb) {
    pthread_mutex_lock(&mutex_ready);
    list_add_in_index(cola_ready->elements, 0, pcb);
    pthread_mutex_unlock(&mutex_ready);
    
    pcb->estado = READY;
    sem_post(&sem_procesos_en_ready);
}

void recibir_pcb_de_cpu(t_pcb* pcb_actualizado, op_code motivo) {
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

    switch(motivo) {
        case INTERRUPCION:
            pcb_actualizado->estado = READY;
            
            pthread_mutex_lock(&mutex_ready);
            queue_push(cola_ready, pcb_actualizado);
            pthread_mutex_unlock(&mutex_ready);
            
            sem_post(&sem_procesos_en_ready);
            log_info(logger,"## (%d) - Desalojado por fin de quantum", pcb_actualizado->pid);
            break;

        case FIN_PROCESO:
            // Lógica para EXIT 
            break;
            
        case SYSCALL:
            // Lógica para BLOCK...
            break;
        
        default:
            log_warning(logger, "Motivo desconocido: %d", motivo);
            break;
    }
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

    printf("Intentando conectar a IP: %s, Puerto: %s\n", ip_kernel_memory, puerto_kernel_memory);
    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    verificar_conexion(socket_kernel_memory);

    lista_modulos_io = list_create();
    pthread_mutex_init(&mutex_lista_io, NULL);
    al_conectarse_nuevo_io = registrar_modulo_io;
    
    cola_new = queue_create();
    cola_ready = queue_create();
    cpus_conectadas = list_create();
    pthread_mutex_init(&mutex_cpus, NULL);

    pthread_mutex_init(&mutex_new, NULL);
    pthread_mutex_init(&mutex_ready, NULL);
    sem_init(&sem_procesos_en_new, 0, 0);

    pthread_t hilo_memoria;
    pthread_create(&hilo_memoria, NULL, hilo_escucha_memoria, NULL);
    pthread_detach(hilo_memoria);

    pthread_t hilo_largo_plazo;
    pthread_create(&hilo_largo_plazo, NULL, hilo_planificador_largo_plazo, NULL);
    pthread_detach(hilo_largo_plazo);

    algoritmo_planificacion = config_get_string_value(config, "PLANIFICATION_ALGORITHM");
    rr_quantum = config_get_int_value(config, "RR_QUANTUM");

    sem_init(&sem_procesos_en_ready, 0, 0);
    sem_init(&sem_cpus_libres, 0, 0);
    
    pthread_t hilo_corto;
    pthread_create(&hilo_corto, NULL, hilo_planificador_corto_plazo, NULL);
    pthread_detach(hilo_corto);

    crear_proceso_inicial(path_proceso_inicial);

    aceptar_conexiones(socket_servidor);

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
    pthread_mutex_unlock(&mutex_lista_io);
    return resultado;
}

// Hilo dedicado a cada módulo IO.
// Espera a que haya trabajo (semáforo), lo despacha al módulo,
// espera que termine (recibir_operacion, igual que atender_cliente),
// y devuelve el proceso a READY.
void* hilo_escucha_io(void* arg) {
    t_io_modulo* mod = (t_io_modulo*)arg;

    while (1) {
        sem_wait(&mod->semaforo);  // bloquea hasta que haya un pedido listo

        pthread_mutex_lock(&mod->mutex);
        t_io_pedido* pedido = queue_pop(mod->cola);
        mod->pcb_actual = pedido->pcb;
        pthread_mutex_unlock(&mod->mutex);

        // enviar el pedido al módulo IO por su socket
        int pid = (int)pedido->pcb->pid;
        send(mod->socket, &pid, sizeof(int), 0);

        int tipo_len = strlen(pedido->tipo) + 1;
        send(mod->socket, &tipo_len, sizeof(int), 0);
        send(mod->socket, pedido->tipo, tipo_len, 0);

        if (strcmp(pedido->tipo, "SLEEP") == 0) {
            send(mod->socket, &pedido->param_int, sizeof(int), 0);
        } else if (strcmp(pedido->tipo, "STDIN") == 0) {
            send(mod->socket, &pedido->param_int, sizeof(int), 0);
        } else if (strcmp(pedido->tipo, "STDOUT") == 0) {
            send(mod->socket, &pedido->param_int, sizeof(int), 0);
            send(mod->socket, pedido->param_str, pedido->param_int, 0);
            free(pedido->param_str);
        }
        free(pedido);

        // esperar que el módulo IO avise que terminó
        // recibir_operacion es la misma función que usa atender_cliente
        int resultado = recibir_operacion(mod->socket);
        if (resultado <= 0) {
            log_error(logger, "## IO '%s' se desconecto", mod->nombre);
            break;
        }

        log_info(logger, "## IO '%s' termino su tarea", mod->nombre);

        pthread_mutex_lock(&mod->mutex);
        t_pcb* terminado = mod->pcb_actual;
        mod->pcb_actual = NULL;
        // si hay más procesos esperando, señalamos para el próximo ciclo
        if (!queue_is_empty(mod->cola)) {
            sem_post(&mod->semaforo);
        }
        pthread_mutex_unlock(&mod->mutex);

        if (terminado != NULL) {
            terminado->estado = READY;
            pthread_mutex_lock(&mutex_ready);
            queue_push(cola_ready, terminado);
            pthread_mutex_unlock(&mutex_ready);
            log_info(logger, "## (%d) Pasa del estado BLOCK al estado READY", terminado->pid);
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
    sem_init(&mod->semaforo, 0, 0);  // empieza en 0: sin trabajo pendiente
    mod->pcb_actual = NULL;

    pthread_mutex_lock(&mutex_lista_io);
    list_add(lista_modulos_io, mod);
    pthread_mutex_unlock(&mutex_lista_io);

    log_info(logger, "## IO '%s' registrado (socket %d)", nombre, socket);

    pthread_t hilo;
    pthread_create(&hilo, NULL, hilo_escucha_io, mod);
    pthread_detach(hilo);
}

void bloqueado_por_irse_a_io(t_pcb* pcb, char* nombre_io, t_io_pedido* pedido) {
    pcb->estado = BLOCK;
    pedido->pcb = pcb;
    log_info(logger, "## (%d) Pasa del estado EXEC al estado BLOCK", pcb->pid);

    t_io_modulo* mod = buscar_modulo_io(nombre_io);
    if (mod == NULL) {
        log_error(logger, "## IO '%s' no esta conectado", nombre_io);
        return;
    }

    pthread_mutex_lock(&mod->mutex);
    queue_push(mod->cola, pedido);
    // si el módulo está libre, señalamos para que el hilo lo atienda ahora mismo
    if (mod->pcb_actual == NULL) {
        sem_post(&mod->semaforo);
    }
    pthread_mutex_unlock(&mod->mutex);
}

