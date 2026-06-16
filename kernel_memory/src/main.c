#include <utils/hello.h>

// int main(int argc, char* argv[]) {
//     saludar("kernel_memory");
//     return 0;
// }

#include "kernel_memory.h"

t_config* config;
t_log* logger;
t_log_level log_level;
char* puerto_escucha;
sem_t sem_cpus_libres;
t_list* lista_procesos;
t_list* lista_huecos;
char* allocation_strategy;

int main(int argc, char* argv[]) {
    saludar("kernel_memory");
    obtener_config();
    
    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
    }
    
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
    aceptar_conexiones(socket_servidor);
    
    return 0;
}

void obtener_config() {
    config = config_create("src/kernel_memory.config");
    if (!config) {
        printf("Error al cargar la configuración\n");
        exit(1);
    }
    puerto_escucha = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));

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