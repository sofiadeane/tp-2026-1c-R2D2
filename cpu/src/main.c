#include <utils/hello.h>
#include "cpu.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>

t_config* config;
t_log* logger;
t_log_level log_level;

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
atomic_int turno_interrumpido = 0; // turno que el kernel pidio desalojar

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

    // Se compara restando: desplazamiento + tam puede dar la vuelta (son uint32_t) y un
    // tamaño enorme pareceria entrar en el segmento.
    if (idx == -1 || tam > tabla_segmentos[idx].limite ||
        desplazamiento > tabla_segmentos[idx].limite - tam) {
        return false;
    }

    *dir_fisica = tabla_segmentos[idx].base + desplazamiento;
    return true;
}

// Se conecta a otro modulo, se identifica como CPU y espera el ok. Devuelve -1 si falla.
static int conectar_modulo(char* ip, char* puerto) {
    int sock = crear_conexion(ip, puerto);
    if (sock == -1) return -1;

    t_modulo mi_credencial = CPU;
    int confirmacion = 0;
    if (!enviar_todo(sock, &mi_credencial, sizeof(int)) ||
        !enviar_todo(sock, &cpu_id, sizeof(int)) ||
        !recibir_todo(sock, &confirmacion, sizeof(int)) || confirmacion != 1) {
        close(sock);
        return -1;
    }
    return sock;
}

// Kernel Memory guarda el codigo y el contexto de todos los procesos: sin el no hay nada
// que esta CPU pueda hacer.
static void abortar_sin_kernel_memory(void) {
    log_error(logger, "Kernel Memory desconectado, abortando ejecucion");
    exit(EXIT_FAILURE);
}

// Busca el índice del MS que contiene dir_fisica. Si ninguno de los conocidos la contiene
// puede ser que se haya conectado uno nuevo despues que esta CPU: se le vuelve a pedir la
// lista a KM y se busca otra vez.
static int buscar_ms(uint32_t dir_fisica) {
    for (int intento = 0; intento < 2; intento++) {
        for (int i = 0; i < num_ms; i++) {
            if (dir_fisica >= lista_ms[i].base_fisica &&
                dir_fisica -  lista_ms[i].base_fisica < lista_ms[i].tamanio)
                return i;
        }
        if (intento == 0) {
            int op = PEDIR_MEMORY_STICKS;
            if (!enviar_todo(socket_kmemory, &op, sizeof(int))) abortar_sin_kernel_memory();
            conectar_memory_sticks();
        }
    }
    return -1;
}

static bool enviar_pedido_ms(int socket, int op, uint32_t dir_local, uint32_t tam) {
    return enviar_todo(socket, &op, sizeof(int)) &&
           enviar_todo(socket, &dir_local, sizeof(uint32_t)) &&
           enviar_todo(socket, &tam, sizeof(uint32_t));
}

// Un pedido de lectura/escritura puede abarcar mas de un Memory Stick (2 o mas):
// se va partiendo en tramos, uno por cada MS involucrado, hasta cubrir tam bytes.
bool leer_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* dest) {
    uint32_t restante  = tam;
    uint32_t dir_actual = dir_fisica;
    char* destino = (char*) dest;

    while (restante > 0) {
        int i = buscar_ms(dir_actual);
        if (i == -1) {
            log_error(logger, "leer_bytes_ms: no se encontro Memory Stick para dir. fisica %u", dir_actual);
            return false;
        }
        uint32_t dir_local = dir_actual - lista_ms[i].base_fisica;
        uint32_t espacio   = lista_ms[i].tamanio - dir_local;
        uint32_t a_leer    = restante < espacio ? restante : espacio;

        int socket = lista_ms[i].socket;
        if (!enviar_pedido_ms(socket, LEER_MEMORIA, dir_local, a_leer) ||
            !recibir_todo(socket, destino, a_leer)) return false;

        destino    += a_leer;
        dir_actual += a_leer;
        restante   -= a_leer;
    }

    uint32_t valor_log = 0;
    memcpy(&valor_log, dest, tam < sizeof(uint32_t) ? tam : sizeof(uint32_t));
    log_info(logger, "PID: %d - Acción: LEER - Dirección Física: %d - Valor: %u", cpu_pid_actual, dir_fisica, valor_log);
    return true;
}

bool escribir_bytes_ms(uint32_t dir_fisica, uint32_t tam, void* src) {
    uint32_t restante  = tam;
    uint32_t dir_actual = dir_fisica;
    char* origen = (char*) src;

    while (restante > 0) {
        int i = buscar_ms(dir_actual);
        if (i == -1) {
            log_error(logger, "escribir_bytes_ms: no se encontro Memory Stick para dir. fisica %u", dir_actual);
            return false;
        }
        uint32_t dir_local = dir_actual - lista_ms[i].base_fisica;
        uint32_t espacio   = lista_ms[i].tamanio - dir_local;
        uint32_t a_escribir = restante < espacio ? restante : espacio;

        int socket = lista_ms[i].socket;
        int ok = 0;
        if (!enviar_pedido_ms(socket, ESCRIBIR_MEMORIA, dir_local, a_escribir) ||
            !enviar_todo(socket, origen, a_escribir) ||
            !recibir_todo(socket, &ok, sizeof(int)) || ok != 1) return false;

        origen     += a_escribir;
        dir_actual += a_escribir;
        restante   -= a_escribir;
    }

    uint32_t valor_log = 0;
    memcpy(&valor_log, src, tam < sizeof(uint32_t) ? tam : sizeof(uint32_t));
    log_info(logger, "PID: %d - Acción: ESCRIBIR - Dirección Física: %d - Valor: %u", cpu_pid_actual, dir_fisica, valor_log);
    return true;
}

// Recibe de KM la lista completa de Memory Sticks y se conecta a los que todavia no
// conocia. La lista solo crece y siempre viene en el mismo orden, el del espacio fisico.
void conectar_memory_sticks(void) {
    int n;
    if (!recibir_todo(socket_kmemory, &n, sizeof(int))) abortar_sin_kernel_memory();

    bool sigue_la_secuencia = true;
    for (int i = 0; i < n; i++) {
        char ip[64];
        char puerto[16];
        int tamanio;
        if (!recibir_cadena(socket_kmemory, ip, sizeof(ip)) ||
            !recibir_cadena(socket_kmemory, puerto, sizeof(puerto)) ||
            !recibir_todo(socket_kmemory, &tamanio, sizeof(int))) abortar_sin_kernel_memory();

        // Si uno falla no se agregan los que siguen: quedarian con una base equivocada y
        // se leeria la memoria de otro proceso. Se reintenta la proxima vez que haga falta.
        if (i < num_ms || i >= MAX_MS || !sigue_la_secuencia) continue;

        int sock = conectar_modulo(ip, puerto);
        if (sock == -1) {
            log_error(logger, "No se pudo conectar al Memory Stick %d (%s:%s)", i, ip, puerto);
            sigue_la_secuencia = false;
            continue;
        }

        uint32_t base = num_ms == 0 ? 0 : lista_ms[num_ms - 1].base_fisica + lista_ms[num_ms - 1].tamanio;
        lista_ms[num_ms] = (t_info_ms) { .socket = sock, .tamanio = tamanio, .base_fisica = base };
        num_ms++;

        log_info(logger, "## Memory Stick %d conectado (%s:%s, %d bytes, base física %u)",
                 i, ip, puerto, tamanio, base);
    }
    log_info(logger, "## %d Memory Stick(s) conectados en total", num_ms);
}

// La interrupcion dice a que turno de ejecucion va dirigida (el mismo numero que vino con
// EJECUTAR_PROCESO). Asi, si llega tarde (el proceso ya se fue por una syscall), no
// desaloja al siguiente; y si llega apenas se despacho el proceso, no se pierde.
void* escuchar_interrupciones(void* arg) {
    (void) arg;
    int cod, turno;
    while ((cod = recibir_operacion(socket_interrupt)) != -1) {
        if (cod != INTERRUPCION || !recibir_todo(socket_interrupt, &turno, sizeof(int))) break;
        atomic_store(&turno_interrumpido, turno);
    }
    return NULL;
}

// ---------------- Decodificacion ----------------

#define MAX_OPERANDOS 2

// Operandos que lleva cada instruccion: 'r' registro, 'n' numero, 't' texto.
static const struct {
    char* nombre;
    char* operandos;
} INSTRUCCIONES[] = {
    { "NOOP",         ""   },
    { "SET",          "rn" },
    { "SUM",          "rr" },
    { "SUB",          "rr" },
    { "JNZ",          "rn" },
    { "MOV_IN",       "r"  },
    { "MOV_OUT",      "r"  },
    { "COPY_MEM",     "r"  },
    { "SLEEP",        "n"  },
    { "STDIN",        "rr" },
    { "STDOUT",       "rr" },
    { "MUTEX_CREATE", "t"  },
    { "MUTEX_LOCK",   "t"  },
    { "MUTEX_UNLOCK", "t"  },
    { "MEM_ALLOC",    "nn" },
    { "MEM_FREE",     "n"  },
    { "INIT_PROC",    "tn" },
    { "EXIT",         ""   },
};

static bool es_registro(char* texto) {
    char* registros[] = { "PC", "AX", "BX", "CX", "DX", "EAX", "EBX", "ECX", "EDX", "SI", "DI" };
    for (size_t i = 0; i < sizeof(registros) / sizeof(registros[0]); i++) {
        if (strcmp(texto, registros[i]) == 0) return true;
    }
    return false;
}

static bool es_numero(char* texto) {
    char* fin;
    errno = 0;
    long long valor = strtoll(texto, &fin, 10);
    return fin != texto && *fin == '\0' && errno == 0 && valor >= INT32_MIN && valor <= UINT32_MAX;
}

static uint32_t a_numero(char* texto) {
    return (uint32_t) strtoll(texto, NULL, 10);
}

// partes[0] es la instruccion y el resto sus operandos (NULL si no estan). Los scripts
// los escribe una persona: hay que comprobar todo antes de usarlo.
static bool instruccion_valida(char** partes) {
    for (size_t i = 0; i < sizeof(INSTRUCCIONES) / sizeof(INSTRUCCIONES[0]); i++) {
        if (strcmp(partes[0], INSTRUCCIONES[i].nombre) != 0) continue;

        char* tipos = INSTRUCCIONES[i].operandos;
        for (int j = 0; tipos[j] != '\0'; j++) {
            char* operando = partes[j + 1];
            if (operando == NULL) return false;
            if (tipos[j] == 'r' && !es_registro(operando)) return false;
            if (tipos[j] == 'n' && !es_numero(operando))   return false;
        }
        return true;
    }
    return false;
}

// ---------------- Avisos a Kernel Scheduler ----------------

static t_paquete* crear_aviso(op_code codigo, int pid) {
    t_paquete* paquete = crear_paquete();
    paquete->codigo_operacion = codigo;
    agregar_a_paquete(paquete, &pid, sizeof(int));
    return paquete;
}

static void agregar_numero(t_paquete* paquete, uint32_t numero) {
    agregar_a_paquete(paquete, &numero, sizeof(uint32_t));
}

static void agregar_texto(t_paquete* paquete, char* texto) {
    agregar_a_paquete(paquete, texto, strlen(texto) + 1);
}

static t_paquete* crear_syscall(int pid, char* nombre) {
    t_paquete* paquete = crear_aviso(SYSCALL, pid);
    agregar_texto(paquete, nombre);
    return paquete;
}

static void enviar_aviso(t_paquete* paquete) {
    enviar_paquete(paquete, socket_kscheduler);
    eliminar_paquete(paquete);
}

static void abortar_proceso(int pid, char* motivo) {
    log_error(logger, "## PID: %d - No puede seguir: %s", pid, motivo);
    t_paquete* paquete = crear_aviso(ABORTAR_PROCESO, pid);
    agregar_texto(paquete, motivo);
    enviar_aviso(paquete);
}

static void enviar_segfault(int pid, char* instruccion, uint32_t dir_logica) {
    log_info(logger, "## PID: %d - SEGFAULT en %s (dir lógica: %u)", pid, instruccion, dir_logica);
    enviar_aviso(crear_aviso(SEG_FAULT, pid));
}

static void guardar_antes_de_irse(int pid, t_registros_cpu contexto) {
    log_info(logger, "## PID: %d - antes de irse: AX=%d BX=%d CX=%d DX=%d EAX=%d EBX=%d ECX=%d EDX=%d SI=%d DI=%d PC=%d",
             pid, contexto.ax, contexto.bx, contexto.cx, contexto.dx,
             contexto.eax, contexto.ebx, contexto.ecx, contexto.edx,
             contexto.si, contexto.di, contexto.pc);
    guardar_contexto(pid, &contexto);
}

// El contexto se guarda ANTES de avisarle al kernel. Al reves, el kernel puede mandar el
// proceso a otra CPU y esa retomaria con los registros viejos.
// Se guarda apuntando a la instruccion siguiente, que es desde donde tiene que seguir.
static void enviar_syscall(t_paquete* syscall, int pid, t_registros_cpu contexto) {
    contexto.pc++;
    guardar_antes_de_irse(pid, contexto);
    enviar_aviso(syscall);
}

static bool kernel_autoriza_seguir(void) {
    int respuesta = 0;
    return recibir_todo(socket_kscheduler, &respuesta, sizeof(int)) && respuesta == 1;
}

// ---------------- Ejecucion ----------------

// Ejecuta una instruccion ya validada. Devuelve false si el proceso dejo la CPU (por una
// syscall, un error o EXIT); en ese caso el kernel ya fue avisado.
static bool ejecutar(int pid, t_registros_cpu* contexto, char** partes) {
    char* instruccion = partes[0];
    bool pc_modificado = false;

    if (strcmp(instruccion, "NOOP") == 0) {

    } else if (strcmp(instruccion, "SET") == 0) {
        escribir_reg(contexto, partes[1], a_numero(partes[2]));
        pc_modificado = strcmp(partes[1], "PC") == 0;

    } else if (strcmp(instruccion, "SUM") == 0) {
        uint32_t resultado = leer_reg(contexto, partes[1]) + leer_reg(contexto, partes[2]);
        escribir_reg(contexto, partes[1], resultado);

    } else if (strcmp(instruccion, "SUB") == 0) {
        uint32_t resultado = leer_reg(contexto, partes[1]) - leer_reg(contexto, partes[2]);
        escribir_reg(contexto, partes[1], resultado);

    } else if (strcmp(instruccion, "JNZ") == 0) {
        if (leer_reg(contexto, partes[1]) != 0) {
            contexto->pc = a_numero(partes[2]);
            pc_modificado = true;
        }

    } else if (strcmp(instruccion, "SLEEP") == 0) {
        t_paquete* p = crear_syscall(pid, "SLEEP");
        agregar_numero(p, a_numero(partes[1]));
        enviar_syscall(p, pid, *contexto);
        return false;

    } else if (strcmp(instruccion, "STDIN") == 0 || strcmp(instruccion, "STDOUT") == 0) {
        t_paquete* p = crear_syscall(pid, instruccion);
        agregar_numero(p, leer_reg(contexto, partes[1])); // direccion logica
        agregar_numero(p, leer_reg(contexto, partes[2])); // tamaño
        enviar_syscall(p, pid, *contexto);
        return false;

    } else if (strcmp(instruccion, "MUTEX_CREATE") == 0) {
        // crear mutex no bloquea al proceso, sigue ejecutando
        t_paquete* p = crear_syscall(pid, "MUTEX_CREATE");
        agregar_texto(p, partes[1]);
        enviar_aviso(p);

    } else if (strcmp(instruccion, "MUTEX_LOCK") == 0) {
        t_paquete* p = crear_aviso(MUTEX_LOCK, pid);
        agregar_texto(p, partes[1]);
        enviar_syscall(p, pid, *contexto); // puede quedar bloqueado, y seguir en otra CPU
        if (!kernel_autoriza_seguir()) return false;

    } else if (strcmp(instruccion, "MUTEX_UNLOCK") == 0) {
        // unlock no bloquea al proceso: solo se va si uso mal el mutex
        t_paquete* p = crear_aviso(MUTEX_UNLOCK, pid);
        agregar_texto(p, partes[1]);
        enviar_aviso(p);
        if (!kernel_autoriza_seguir()) return false;

    } else if (strcmp(instruccion, "MEM_ALLOC") == 0) {
        t_paquete* p = crear_syscall(pid, "MEM_ALLOC");
        agregar_numero(p, a_numero(partes[1])); // id del segmento
        agregar_numero(p, a_numero(partes[2])); // tamaño
        enviar_syscall(p, pid, *contexto);
        return false;

    } else if (strcmp(instruccion, "MEM_FREE") == 0) {
        t_paquete* p = crear_syscall(pid, "MEM_FREE");
        agregar_numero(p, a_numero(partes[1]));
        enviar_syscall(p, pid, *contexto);
        return false;

    } else if (strcmp(instruccion, "INIT_PROC") == 0) {
        // el kernel nos devuelve el mismo PID enseguida para que sigamos
        t_paquete* p = crear_syscall(pid, "INIT_PROC");
        agregar_texto(p, partes[1]);
        agregar_numero(p, a_numero(partes[2])); // prioridad
        enviar_syscall(p, pid, *contexto);
        return false;

    } else if (strcmp(instruccion, "MOV_IN") == 0 || strcmp(instruccion, "MOV_OUT") == 0) {
        bool es_lectura = strcmp(instruccion, "MOV_IN") == 0;
        uint32_t dir_logica = leer_reg(contexto, es_lectura ? "SI" : "DI");
        uint32_t tam = tamanio_reg(partes[1]);
        uint32_t dir_fisica;
        if (!traducir_direccion(dir_logica, tam, &dir_fisica)) {
            enviar_segfault(pid, instruccion, dir_logica);
            return false;
        }

        uint32_t valor = es_lectura ? 0 : leer_reg(contexto, partes[1]);
        bool salio_bien = es_lectura ? leer_bytes_ms(dir_fisica, tam, &valor)
                                     : escribir_bytes_ms(dir_fisica, tam, &valor);
        if (!salio_bien) {
            abortar_proceso(pid, "MEMORIA_INACCESIBLE");
            return false;
        }
        if (es_lectura) {
            escribir_reg(contexto, partes[1], valor);
            pc_modificado = strcmp(partes[1], "PC") == 0;
        }

    } else if (strcmp(instruccion, "COPY_MEM") == 0) {
        uint32_t tam = leer_reg(contexto, partes[1]);
        uint32_t dir_origen = leer_reg(contexto, "SI");
        uint32_t dir_destino = leer_reg(contexto, "DI");
        uint32_t fis_origen, fis_destino;
        if (!traducir_direccion(dir_origen, tam, &fis_origen)) {
            enviar_segfault(pid, "COPY_MEM origen", dir_origen);
            return false;
        }
        if (!traducir_direccion(dir_destino, tam, &fis_destino)) {
            enviar_segfault(pid, "COPY_MEM destino", dir_destino);
            return false;
        }

        void* buf = malloc(tam + 1);
        bool salio_bien = leer_bytes_ms(fis_origen, tam, buf) && escribir_bytes_ms(fis_destino, tam, buf);
        free(buf);
        if (!salio_bien) {
            abortar_proceso(pid, "MEMORIA_INACCESIBLE");
            return false;
        }

    } else if (strcmp(instruccion, "EXIT") == 0) {
        enviar_aviso(crear_aviso(FIN_PROCESO, pid));
        return false;
    }

    if (!pc_modificado) contexto->pc++;
    return true;
}

static void ejecutar_proceso(int pid, int turno) {
    t_registros_cpu contexto;
    if (!pedir_contexto(pid, &contexto)) {
        abortar_proceso(pid, "SIN_CONTEXTO");
        return;
    }
    log_info(logger, "## PID: %d - volviendo: AX=%d BX=%d CX=%d DX=%d EAX=%d EBX=%d ECX=%d EDX=%d SI=%d DI=%d PC=%d",
             pid, contexto.ax, contexto.bx, contexto.cx, contexto.dx,
             contexto.eax, contexto.ebx, contexto.ecx, contexto.edx,
             contexto.si, contexto.di, contexto.pc);

    while (1) {
        char* linea = fetch(pid, contexto.pc);
        if (linea == NULL) { // el script se termino sin un EXIT
            abortar_proceso(pid, "INSTRUCCION_INVALIDA");
            return;
        }

        // decode
        char* resto = linea;
        char* partes[1 + MAX_OPERANDOS] = { NULL };
        char texto[strlen(linea) + 1];
        strcpy(texto, linea);
        for (int i = 0; i < 1 + MAX_OPERANDOS; i++) partes[i] = strtok_r(resto, " \t\r", &resto);

        // execute (un renglon en blanco no hace nada)
        bool sigue = true;
        if (partes[0] == NULL) {
            contexto.pc++;
        } else if (!instruccion_valida(partes)) {
            log_error(logger, "## PID: %d - No se entiende la instruccion %u: '%s'", pid, contexto.pc, texto);
            abortar_proceso(pid, "INSTRUCCION_INVALIDA");
            sigue = false;
        } else {
            char* params = strchr(texto, ' ');
            log_info(logger, "## PID: %d - Ejecutando: %s - %s", pid, partes[0], params == NULL ? "" : params + 1);
            sigue = ejecutar(pid, &contexto, partes);
        }
        free(linea);
        if (!sigue) return;

        // check interrupt
        int esperado = turno;
        if (atomic_compare_exchange_strong(&turno_interrumpido, &esperado, 0)) {
            log_info(logger, "## Interrupción recibida");
            guardar_antes_de_irse(pid, contexto);
            enviar_aviso(crear_aviso(INTERRUPCION, pid));
            return;
        }
    }
}

void ciclo_cpu(void) {
    while (recibir_operacion(socket_kscheduler) == EJECUTAR_PROCESO) {
        t_list* campos = recibir_campos(socket_kscheduler, "ii"); // pid, turno
        if (campos == NULL) break;
        cpu_pid_actual = *(int*) list_get(campos, 0);
        int turno      = *(int*) list_get(campos, 1);
        list_destroy_and_destroy_elements(campos, free);

        ejecutar_proceso(cpu_pid_actual, turno);
    }
}

// Le pide a Kernel Memory los registros y la tabla de segmentos del proceso.
// Devuelve false si Kernel Memory no conoce ese PID.
bool pedir_contexto(int pid, t_registros_cpu* contexto) {
    t_paquete* paquete = crear_aviso(PEDIR_CONTEXTO, pid);
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);

    int tamanio;
    char* buffer = recibir_buffer(&tamanio, socket_kmemory);
    if (buffer == NULL) abortar_sin_kernel_memory();

    num_segmentos = 0;
    int tamanio_fijo = sizeof(t_registros_cpu) + sizeof(int);
    bool valido = tamanio >= tamanio_fijo;
    if (valido) {
        int cantidad;
        memcpy(contexto, buffer, sizeof(t_registros_cpu));
        memcpy(&cantidad, buffer + sizeof(t_registros_cpu), sizeof(int));

        valido = cantidad >= 0 && cantidad <= MAX_SEGMENTOS &&
                 tamanio == tamanio_fijo + cantidad * (int) sizeof(t_segmento);
        if (valido) {
            memcpy(tabla_segmentos, buffer + tamanio_fijo, cantidad * sizeof(t_segmento));
            num_segmentos = cantidad;
        }
    }

    free(buffer);
    return valido;
}

// Espera la confirmacion de KM: hasta que no la tiene, otra CPU podria leer el contexto viejo.
void guardar_contexto(int pid, t_registros_cpu* contexto) {
    t_paquete* paquete = crear_aviso(GUARDAR_CONTEXTO, pid);
    agregar_a_paquete(paquete, contexto, sizeof(t_registros_cpu));
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);

    int ok;
    if (!recibir_todo(socket_kmemory, &ok, sizeof(int))) abortar_sin_kernel_memory();
}

// Devuelve NULL si el script no tiene una instruccion en esa posicion.
char* fetch(int pid, uint32_t program_counter) {
    t_paquete* paquete = crear_aviso(PEDIR_INSTRUCCIONES, pid);
    agregar_numero(paquete, program_counter);
    enviar_paquete(paquete, socket_kmemory);
    eliminar_paquete(paquete);

    log_info(logger, "## PID: %d - FETCH - Program Counter: %d", pid, program_counter);

    int size;
    char* instruccion = NULL;
    if (recibir_operacion(socket_kmemory) == -1 ||
        (instruccion = recibir_buffer(&size, socket_kmemory)) == NULL) abortar_sin_kernel_memory();

    if (size == 0) {
        free(instruccion);
        return NULL;
    }
    return instruccion;
}

static int conectar_o_salir(char* ip, char* puerto, char* nombre) {
    int sock = conectar_modulo(ip, puerto);
    if (sock == -1) {
        log_error(logger, "No se pudo conectar con %s (%s:%s)", nombre, ip, puerto);
        exit(EXIT_FAILURE);
    }
    log_info(logger, "Handshake exitoso con %s", nombre);
    return sock;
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

   socket_kscheduler = conectar_o_salir(ip_kscheduler, puerto_kscheduler, "kernel scheduler");
   socket_kmemory    = conectar_o_salir(ip_kmemory, puerto_kmemory, "kernel memory");

   // KM manda la lista de MSes justo después del handshake
   conectar_memory_sticks();

   socket_interrupt  = conectar_o_salir(ip_kscheduler, puerto_kinterrupt, "canal de interrupciones");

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
   if ((int) segment_max_size <= 0) {
       printf("ERROR: SEGMENT_MAX_SIZE tiene que ser mayor a 0\n");
       exit(EXIT_FAILURE);
   }
}