#include <utils/hello.h>
#include "cpu.h"
#include <stdbool.h>

t_config* config;
t_log* logger;
t_log_level log_level;

// Requerida por utils.c pero no usada directamente por CPU
sem_t sem_cpus_libres;

char* ip_kscheduler;
char* puerto_kscheduler;
int socket_kscheduler;

char* ip_kmemory;
char* puerto_kmemory;
int socket_kmemory;


t_info_ms lista_ms[MAX_MS];
int num_ms = 0;
int cpu_pid_actual = -1; // PID del proceso en ejecucion (para logs de lectura/escritura)

char* puerto_kinterrupt;
int socket_interrupt;
volatile int hay_interrupcion = 0;

int cpu_id;


uint32_t segment_max_size;
t_segmento tabla_segmentos[MAX_SEGMENTOS];
int num_segmentos = 0;


uint32_t leer_reg(t_registros_cpu* ctx, char* nombre) {
    if (strcmp(nombre, "PC") == 0)  return ctx->pc;
    if (strcmp(nombre, "AX") == 0)  return ctx->ax;
    if (strcmp(nombre, "BX") == 0)  return ctx->bx;
    if (strcmp(nombre, "CX") == 0)  return ctx->cx;
    if (strcmp(nombre, "DX") == 0)  return ctx->dx;
    if (strcmp(nombre, "EAX") == 0) return ctx->eax;
    if (strcmp(nombre, "EBX") == 0) return ctx->ebx;
    if (strcmp(nombre, "ECX") == 0) return ctx->ecx;
    if (strcmp(nombre, "EDX") == 0) return ctx->edx;
    if (strcmp(nombre, "SI") == 0)  return ctx->si;
    if (strcmp(nombre, "DI") == 0)  return ctx->di;
    return 0;
}

void escribir_reg(t_registros_cpu* ctx, char* nombre, uint32_t valor) {
    if (strcmp(nombre, "PC") == 0)  { ctx->pc  = valor; return; }
    if (strcmp(nombre, "AX") == 0)  { ctx->ax  = (uint8_t)valor; return; }
    if (strcmp(nombre, "BX") == 0)  { ctx->bx  = (uint8_t)valor; return; }
    if (strcmp(nombre, "CX") == 0)  { ctx->cx  = (uint8_t)valor; return; }
    if (strcmp(nombre, "DX") == 0)  { ctx->dx  = (uint8_t)valor; return; }
    if (strcmp(nombre, "EAX") == 0) { ctx->eax = valor; return; }
    if (strcmp(nombre, "EBX") == 0) { ctx->ebx = valor; return; }
    if (strcmp(nombre, "ECX") == 0) { ctx->ecx = valor; return; }
    if (strcmp(nombre, "EDX") == 0) { ctx->edx = valor; return; }
    if (strcmp(nombre, "SI") == 0)  { ctx->si  = valor; return; }
    if (strcmp(nombre, "DI") == 0)  { ctx->di  = valor; return; }
}


// 

static int tamanio_reg(char* nombre) {
    if (strcmp(nombre, "AX") == 0 || strcmp(nombre, "BX") == 0 ||
        strcmp(nombre, "CX") == 0 || strcmp(nombre, "DX") == 0) return 1;
    return 4;
}

bool traducir_direccion(uint32_t dir_logica, uint32_t tam, uint32_t* dir_fisica) {
    int id_seg = dir_logica / segment_max_size;
    uint32_t desplazamiento = dir_logica % segment_max_size;

    int idx = -1;
    for (int i = 0; i < num_segmentos; i++) {
        if (tabla_segmentos[i].id_segmento == id_seg) {
            idx = i;
            break;
        }
    }

    if (idx == -1 || desplazamiento + tam > tabla_segmentos[idx].limite) {
        return false;
    }

    *dir_fisica = tabla_segmentos[idx].base + desplazamiento;
    return true;
}

void enviar_segfault(int pid) {
    t_paquete* p = crear_paquete();
    p->codigo_operacion = SEG_FAULT;
    agregar_a_paquete(p, &pid, sizeof(int));
    enviar_paquete(p, socket_kscheduler);
    eliminar_paquete(p);
}

// busca el índice del MS que contiene dir_fisica
static int buscar_ms(uint32_t dir_fisica) {
    for (int i = 0; i < num_ms; i++) {
        if (dir_fisica >= lista_ms[i].base_fisica &&
            dir_fisica <  lista_ms[i].base_fisica + lista_ms[i].tamanio)
            return i;
    }
    return -1;
}

// Un pedido de lectura/escritura puede abarcar mas de un Memory Stick (2 o mas):
// se va partiendo en tramos, uno por cada MS involucrado, hasta cubrir tam bytes.
void leer_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* dest) {
    uint32_t restante  = tam;
    uint32_t dir_actual = dir_fisica;
    char* destino = (char*) dest;

    while (restante > 0) {
        int i = buscar_ms(dir_actual);
        if (i == -1) {
            log_error(logger, "leer_bytes_ms: no se encontro Memory Stick para dir. fisica %u", dir_actual);
            return;
        }
        uint32_t dir_local = dir_actual - lista_ms[i].base_fisica;
        uint32_t espacio   = lista_ms[i].tamanio - dir_local;
        uint32_t a_leer    = restante < espacio ? restante : espacio;

        int op = LEER_MEMORIA;
        send(lista_ms[i].socket, &op, sizeof(int), 0);
        send(lista_ms[i].socket, &dir_local, sizeof(uint32_t), 0);
        send(lista_ms[i].socket, &a_leer, sizeof(uint32_t), 0);
        recv(lista_ms[i].socket, destino, a_leer, MSG_WAITALL);

        destino    += a_leer;
        dir_actual += a_leer;
        restante   -= a_leer;
    }

    uint32_t valor_log = 0;
    memcpy(&valor_log, dest, tam < sizeof(uint32_t) ? tam : sizeof(uint32_t));
    log_info(logger, "PID: %d - Acción: LEER - Dirección Física: %d - Valor: %u", cpu_pid_actual, dir_fisica, valor_log);
}

void escribir_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* src) {
    uint32_t restante  = tam;
    uint32_t dir_actual = dir_fisica;
    char* origen = (char*) src;

    while (restante > 0) {
        int i = buscar_ms(dir_actual);
        if (i == -1) {
            log_error(logger, "escribir_bytes_ms: no se encontro Memory Stick para dir. fisica %u", dir_actual);
            return;
        }
        uint32_t dir_local = dir_actual - lista_ms[i].base_fisica;
        uint32_t espacio   = lista_ms[i].tamanio - dir_local;
        uint32_t a_escribir = restante < espacio ? restante : espacio;

        int op = ESCRIBIR_MEMORIA;
        send(lista_ms[i].socket, &op, sizeof(int), 0);
        send(lista_ms[i].socket, &dir_local, sizeof(uint32_t), 0);
        send(lista_ms[i].socket, &a_escribir, sizeof(uint32_t), 0);
        send(lista_ms[i].socket, origen, a_escribir, 0);
        int ok;
        recv(lista_ms[i].socket, &ok, sizeof(int), MSG_WAITALL);

        origen     += a_escribir;
        dir_actual += a_escribir;
        restante   -= a_escribir;
    }

    uint32_t valor_log = 0;
    memcpy(&valor_log, src, tam < sizeof(uint32_t) ? tam : sizeof(uint32_t));
    log_info(logger, "PID: %d - Acción: ESCRIBIR - Dirección Física: %d - Valor: %u", cpu_pid_actual, dir_fisica, valor_log);
}

void conectar_memory_sticks(t_modulo mi_credencial) {
    int n;
    recv(socket_kmemory, &n, sizeof(int), MSG_WAITALL);
    num_ms = 0;
    uint32_t base = 0;
    for (int i = 0; i < n && i < MAX_MS; i++) {
        int ip_len;
        char ip[64] = {0};
        recv(socket_kmemory, &ip_len, sizeof(int), MSG_WAITALL);
        recv(socket_kmemory, ip, ip_len, MSG_WAITALL);

        int puerto_len;
        char puerto[16] = {0};
        recv(socket_kmemory, &puerto_len, sizeof(int), MSG_WAITALL);
        recv(socket_kmemory, puerto, puerto_len, MSG_WAITALL);

        int tamanio;
        recv(socket_kmemory, &tamanio, sizeof(int), MSG_WAITALL);

        int sock = crear_conexion(ip, puerto);
        if (sock == -1) {
            log_error(logger, "No se pudo conectar al Memory Stick %d (%s:%s)", i, ip, puerto);
            continue;
        }
        send(sock, &mi_credencial, sizeof(int), 0);
        send(sock, &cpu_id, sizeof(int), 0);
        int ok = 0;
        recv(sock, &ok, sizeof(int), MSG_WAITALL);

        lista_ms[num_ms].socket      = sock;
        lista_ms[num_ms].tamanio     = (uint32_t)tamanio;
        lista_ms[num_ms].base_fisica = base;
        base += (uint32_t)tamanio;
        num_ms++;

        log_info(logger, "## Memory Stick %d conectado (%s:%s, %d bytes, base física %d)",
                 num_ms - 1, ip, puerto, tamanio, lista_ms[num_ms - 1].base_fisica);
    }
    log_info(logger, "## %d Memory Stick(s) conectados en total", num_ms);
}

void* escuchar_interrupciones(void* arg) {
    while (1) {
        op_code cod = recibir_operacion(socket_interrupt);
        if (cod == -1) break;
        if (cod == INTERRUPCION) hay_interrupcion = 1;
    }
    return NULL;
}

void ciclo_cpu(void) {
    while (1) { // ciclo infinito
        op_code codigo_operacion = recibir_operacion(socket_kscheduler);
        if (codigo_operacion == -1) break;  
        if (codigo_operacion != EJECUTAR_PROCESO) continue; 

        // recibir el PID
        t_list* lista_completa = recibir_paquete(socket_kscheduler);
        int pid = *(int*)list_get(lista_completa, 0);
        cpu_pid_actual = pid;
        list_destroy_and_destroy_elements(lista_completa, free);

        // pedir contexto a KM
        t_registros_cpu contexto = pedir_contexto(pid);
        log_info(logger, "## PID: %d - volviendo: AX=%d BX=%d CX=%d DX=%d EAX=%d EBX=%d ECX=%d EDX=%d SI=%d DI=%d PC=%d",
                 pid, contexto.ax, contexto.bx, contexto.cx, contexto.dx,
                 contexto.eax, contexto.ebx, contexto.ecx, contexto.edx,
                 contexto.si, contexto.di, contexto.pc);

        hay_interrupcion = 0;
        bool seguir_ejecutando = true;
        bool guardar_al_salir = true;
        // Si el proceso ya se va por su propia syscall (SLEEP, MEM_ALLOC, EXIT, etc)
        // no hay que avisarle ademas al kernel que hubo una INTERRUPCION, aunque haya
        // llegado justo en ese momento. Si lo hacemos, el kernel piensa que este PID
        // quedo libre de nuevo y lo manda a OTRA cpu, mientras esta todavia esta
        // esperando la respuesta de la syscall original -> mismo PID corriendo en 2 CPUs.
        bool desalojado_por_syscall = false;
        while (seguir_ejecutando) {
        char* instruccion = fetch(pid, contexto.pc);
        if (instruccion == NULL) {
            log_error(logger, "## PID: %d - Kernel Memory desconectado, abortando ejecucion", pid);
            exit(EXIT_FAILURE);
        }

        // decode
        char** partes = string_split(instruccion, " ");

        // execute
        bool pc_modificado = false;

        char* params = instruccion + strlen(partes[0]);
        if (*params == ' ') params++;
        log_info(logger, "## PID: %d - Ejecutando: %s - %s", pid, partes[0], params);

        if (strcmp(partes[0], "NOOP") == 0) {


        } else if (strcmp(partes[0], "SET") == 0) {
            escribir_reg(&contexto, partes[1], atoi(partes[2]));
            if (strcmp(partes[1], "PC") == 0) pc_modificado = true;

        } else if (strcmp(partes[0], "SUM") == 0) {
            uint32_t resultado = leer_reg(&contexto, partes[1]) + leer_reg(&contexto, partes[2]);
            escribir_reg(&contexto, partes[1], resultado);

        } else if (strcmp(partes[0], "SUB") == 0) {
            uint32_t resultado = leer_reg(&contexto, partes[1]) - leer_reg(&contexto, partes[2]);
            escribir_reg(&contexto, partes[1], resultado);

        } else if (strcmp(partes[0], "JNZ") == 0) {
            if (leer_reg(&contexto, partes[1]) != 0) {
                contexto.pc = atoi(partes[2]);
                pc_modificado = true;
            }

        } else if (strcmp(partes[0], "SLEEP") == 0) {
            int tiempo = atoi(partes[1]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "SLEEP", strlen("SLEEP") + 1);
            agregar_a_paquete(p, &tiempo, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            desalojado_por_syscall = true;

        } else if (strcmp(partes[0], "STDIN") == 0) {
            uint32_t dir_logica = leer_reg(&contexto, partes[1]);
            uint32_t tam = leer_reg(&contexto, partes[2]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "STDIN", strlen("STDIN") + 1);
            agregar_a_paquete(p, &dir_logica, sizeof(uint32_t));
            agregar_a_paquete(p, &tam, sizeof(uint32_t));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            desalojado_por_syscall = true;

        } else if (strcmp(partes[0], "STDOUT") == 0) {
            uint32_t dir_logica = leer_reg(&contexto, partes[1]);
            uint32_t tam = leer_reg(&contexto, partes[2]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "STDOUT", strlen("STDOUT") + 1);
            agregar_a_paquete(p, &dir_logica, sizeof(uint32_t));
            agregar_a_paquete(p, &tam, sizeof(uint32_t));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            desalojado_por_syscall = true;

        } else if (strcmp(partes[0], "MUTEX_CREATE") == 0) {
            int len = strlen(partes[1]) + 1;
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "MUTEX_CREATE", strlen("MUTEX_CREATE") + 1);
            agregar_a_paquete(p, partes[1], len);
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            // crear mutex no bloquea al proceso, sigue ejecutando

        } else if (strcmp(partes[0], "MUTEX_LOCK") == 0) {
            int len = strlen(partes[1]) + 1;
            t_paquete* p = crear_paquete();
            p->codigo_operacion = MUTEX_LOCK;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, partes[1], len);
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            int respuesta_lock = 0;
            recv(socket_kscheduler, &respuesta_lock, sizeof(int), 0);
            if (respuesta_lock != 1) { // bloqueado
                seguir_ejecutando = false;
                desalojado_por_syscall = true;
            }

        } else if (strcmp(partes[0], "MUTEX_UNLOCK") == 0) {
            int len = strlen(partes[1]) + 1;
            t_paquete* p = crear_paquete();
            p->codigo_operacion = MUTEX_UNLOCK;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, partes[1], len);
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            int respuesta_unlock = 0;
            recv(socket_kscheduler, &respuesta_unlock, sizeof(int), 0);
            // unlock no bloquea al proceso, sigue ejecutando

        } else if (strcmp(partes[0], "MEM_ALLOC") == 0) {
            int id_seg = atoi(partes[1]);
            int tam = atoi(partes[2]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "MEM_ALLOC", strlen("MEM_ALLOC") + 1);
            agregar_a_paquete(p, &id_seg, sizeof(int));
            agregar_a_paquete(p, &tam, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            desalojado_por_syscall = true;

        } else if (strcmp(partes[0], "MEM_FREE") == 0) {
            int id_seg = atoi(partes[1]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "MEM_FREE", strlen("MEM_FREE") + 1);
            agregar_a_paquete(p, &id_seg, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            desalojado_por_syscall = true;

        } else if (strcmp(partes[0], "INIT_PROC") == 0) {
            int len = strlen(partes[1]) + 1;
            int prioridad = atoi(partes[2]);
            t_paquete* p = crear_paquete();
            p->codigo_operacion = SYSCALL;
            agregar_a_paquete(p, &pid, sizeof(int));
            agregar_a_paquete(p, "INIT_PROC", strlen("INIT_PROC") + 1);
            agregar_a_paquete(p, partes[1], len);
            agregar_a_paquete(p, &prioridad, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            // aca tampoco: el kernel nos devuelve el mismo PID de una para que sigamos
            desalojado_por_syscall = true;

        // 
        } else if (strcmp(partes[0], "MOV_IN") == 0) {
            uint32_t dir_logica = leer_reg(&contexto, "SI");
            uint32_t tam = tamanio_reg(partes[1]);
            uint32_t dir_fisica;
            if (!traducir_direccion(dir_logica, tam, &dir_fisica)) {
                log_info(logger, "## PID: %d - SEGFAULT en MOV_IN (dir lógica: %d)", pid, dir_logica);
                enviar_segfault(pid);
                guardar_al_salir = false;
                seguir_ejecutando = false;
                desalojado_por_syscall = true;
            } else {
                uint32_t valor = 0;
                leer_bytes_ms(dir_fisica, tam, &valor);
                escribir_reg(&contexto, partes[1], valor);
            }

        } else if (strcmp(partes[0], "MOV_OUT") == 0) {
            uint32_t dir_logica = leer_reg(&contexto, "DI");
            uint32_t tam = tamanio_reg(partes[1]);
            uint32_t dir_fisica;
            if (!traducir_direccion(dir_logica, tam, &dir_fisica)) {
                log_info(logger, "## PID: %d - SEGFAULT en MOV_OUT (dir lógica: %d)", pid, dir_logica);
                enviar_segfault(pid);
                guardar_al_salir = false;
                seguir_ejecutando = false;
                desalojado_por_syscall = true;
            } else {
                uint32_t valor = leer_reg(&contexto, partes[1]);
                escribir_bytes_ms(dir_fisica, tam, &valor);
            }

        } else if (strcmp(partes[0], "COPY_MEM") == 0) {
            uint32_t tam = leer_reg(&contexto, partes[1]);
            uint32_t dir_origen = leer_reg(&contexto, "SI");
            uint32_t dir_destino = leer_reg(&contexto, "DI");
            uint32_t fis_origen, fis_destino;
            if (!traducir_direccion(dir_origen, tam, &fis_origen)) {
                log_info(logger, "## PID: %d - SEGFAULT en COPY_MEM origen (dir lógica: %d)", pid, dir_origen);
                enviar_segfault(pid);
                guardar_al_salir = false;
                seguir_ejecutando = false;
                desalojado_por_syscall = true;
            } else if (!traducir_direccion(dir_destino, tam, &fis_destino)) {
                log_info(logger, "## PID: %d - SEGFAULT en COPY_MEM destino (dir lógica: %d)", pid, dir_destino);
                enviar_segfault(pid);
                guardar_al_salir = false;
                seguir_ejecutando = false;
                desalojado_por_syscall = true;
            } else {
                void* buf = malloc(tam);
                leer_bytes_ms(fis_origen, tam, buf);
                escribir_bytes_ms(fis_destino, tam, buf);
                free(buf);
            }

        } else if (strcmp(partes[0], "EXIT") == 0) {
            t_paquete* p = crear_paquete();
            p->codigo_operacion = FIN_PROCESO;
            agregar_a_paquete(p, &pid, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
            seguir_ejecutando = false;
            guardar_al_salir = false;
            desalojado_por_syscall = true;

        }

        if (!pc_modificado) contexto.pc++;
        string_array_destroy(partes);
        free(instruccion);
        if (!desalojado_por_syscall && hay_interrupcion) {
            log_info(logger, "## Interrupción recibida");
            seguir_ejecutando = false;
        }
        }


        if (guardar_al_salir) {
            log_info(logger, "## PID: %d - antes de irse: AX=%d BX=%d CX=%d DX=%d EAX=%d EBX=%d ECX=%d EDX=%d SI=%d DI=%d PC=%d",
                     pid, contexto.ax, contexto.bx, contexto.cx, contexto.dx,
                     contexto.eax, contexto.ebx, contexto.ecx, contexto.edx,
                     contexto.si, contexto.di, contexto.pc);
            guardar_contexto(pid, &contexto);
        }
        if (!desalojado_por_syscall && hay_interrupcion) {
            hay_interrupcion = 0;
            t_paquete* p = crear_paquete();
            p->codigo_operacion = INTERRUPCION;
            agregar_a_paquete(p, &pid, sizeof(int));
            enviar_paquete(p, socket_kscheduler);
            eliminar_paquete(p);
        }
        hay_interrupcion = 0;
    }
}

t_registros_cpu pedir_contexto(int pid) { 
    // devuelve el contexto del proceso con el PID dado en forma de struct, obteniéndolo del kernel memory
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = PEDIR_CONTEXTO;
    agregar_a_paquete(paquete, &pid, sizeof(int));
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);

    t_registros_cpu contexto;
    int tamanio_buffer;
    void* buffer = recibir_buffer(&tamanio_buffer, socket_kmemory);

    int offset = 0;
    memcpy(&contexto, buffer + offset, sizeof(t_registros_cpu));
    offset += sizeof(t_registros_cpu);

    // 
    num_segmentos = 0;
    if (tamanio_buffer > offset) {
        memcpy(&num_segmentos, buffer + offset, sizeof(int));
        offset += sizeof(int);
        for (int i = 0; i < num_segmentos && i < MAX_SEGMENTOS; i++) {
            memcpy(&tabla_segmentos[i], buffer + offset, sizeof(t_segmento));
            offset += sizeof(t_segmento);
        }
    }

    free(buffer);
    return contexto;
}

void guardar_contexto(int pid, t_registros_cpu* contexto) {
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = GUARDAR_CONTEXTO;
    agregar_a_paquete(paquete, &pid, sizeof(int));
    agregar_a_paquete(paquete, contexto, sizeof(t_registros_cpu));
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);
}

char* fetch(int pid, uint32_t program_counter) {
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = PEDIR_INSTRUCCIONES;
    agregar_a_paquete(paquete, &pid, sizeof(int));
    agregar_a_paquete(paquete, &program_counter, sizeof(uint32_t));
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);

    log_info(logger, "## PID: %d - FETCH - Program Counter: %d", pid, program_counter);

    if (recibir_operacion(socket_kmemory) == -1) {
        log_error(logger, "Kernel Memory se desconectó durante FETCH");
        return NULL;
    }
    int size;
    char* instruccion = recibir_buffer(&size, socket_kmemory);
    return instruccion;
}



int main(int argc, char* argv[]) {
   if (argc < 3) {
       printf("Uso: %s <path_config> <cpu_id>\n", argv[0]);
       return EXIT_FAILURE;
   }
   saludar("cpu");
   obtener_config(argv[1]);
   cpu_id = atoi(argv[2]);

   char nombre_log[32];
   snprintf(nombre_log, sizeof(nombre_log), "cpu_%d.log", cpu_id);
   logger = log_create(nombre_log, "CPU", true, log_level);

    // conexion a Kernel Scheduler 
   socket_kscheduler = crear_conexion(ip_kscheduler, puerto_kscheduler);
   if (socket_kscheduler == -1) {
       log_error(logger, "No se pudo conectar al kernel scheduler");
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al kernel scheduler");


   t_modulo mi_credencial = CPU;
   if (send(socket_kscheduler, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }
   if (send(socket_kscheduler, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }
   int confirmacion = 0;
   if (recv(socket_kscheduler, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con kernel scheduler");
   } else {
       log_error(logger, "Error en handshake con kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }


    // conexion a Kernel Memory
   socket_kmemory = crear_conexion(ip_kmemory, puerto_kmemory);
   if (socket_kmemory == -1) {
       log_error(logger, "No se pudo conectar al kernel memory");
       close(socket_kscheduler);  // cierro el socket ya que se conectó exitosamente antes
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al kernel memory");


   if (send(socket_kmemory, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory); // cierro ambos sockets por el error de conexion
       return EXIT_FAILURE;
   }
   if (send(socket_kmemory, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }
   confirmacion = 0;
   if (recv(socket_kmemory, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con kernel memory");
   } else {
       log_error(logger, "Error en handshake con kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }

   // KM manda la lista de MSes justo después del handshake
   conectar_memory_sticks(mi_credencial);
   log_info(logger, "KM manda lista de Mses");

    // conexion canal de interrupciones (KS)
   socket_interrupt = crear_conexion(ip_kscheduler, puerto_kinterrupt);
   if (socket_interrupt == -1) {
       log_error(logger, "No se pudo conectar al canal de interrupciones");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al canal de interrupciones del kernel scheduler");

   if (send(socket_interrupt, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al canal de interrupciones");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_interrupt);
       return EXIT_FAILURE;
   }
   if (send(socket_interrupt, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al canal de interrupciones");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_interrupt);
       return EXIT_FAILURE;
   }
   confirmacion = 0;
   if (recv(socket_interrupt, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con canal de interrupciones");
   } else {
       log_error(logger, "Error en handshake del canal de interrupciones");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_interrupt);
       return EXIT_FAILURE;
   }


   pthread_t hilo_interrupt;
   pthread_create(&hilo_interrupt, NULL, escuchar_interrupciones, NULL);
   pthread_detach(hilo_interrupt);

   ciclo_cpu();
   
   close(socket_kscheduler);
   close(socket_interrupt);
   close(socket_kmemory);
   for (int i = 0; i < num_ms; i++) close(lista_ms[i].socket);
   log_destroy(logger);
   config_destroy(config);


   return EXIT_SUCCESS;
}


void obtener_config(char* path_config) {
   config = config_create(path_config);
   if (config == NULL) {
       printf("ERROR: No se pudo leer el archivo de configuracion en: %s\n", path_config);
       exit(EXIT_FAILURE);
   }

   ip_kscheduler = config_get_string_value(config, "IP_KSCHEDULER");
   puerto_kscheduler = config_get_string_value(config, "PUERTO_KSCHEDULER");
   puerto_kinterrupt = config_get_string_value(config, "PUERTO_KINTERRUPT");

   ip_kmemory = config_get_string_value(config, "IP_KMEMORY");
   puerto_kmemory = config_get_string_value(config, "PUERTO_KMEMORY");

   // ip y puerto del Memory Stick ya no vienen del config, los manda el Kernel memory al conectarse

   log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
   segment_max_size = config_get_int_value(config, "SEGMENT_MAX_SIZE"); 
}