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

void* manejar_cliente(void* args) {
    t_cliente* cliente = (t_cliente*)args;
  
    int ok = 1;
    if (strcmp(cliente->tipo, "CPU") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## CPU %d conectada y lista", cliente->id);
    }
    else if (strcmp(cliente->tipo, "KERNEL") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## Kernel Scheduler conectado y listo (socket %d)", cliente->socket);
    }
    else if (strcmp(cliente->tipo, "SWAP") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## SWAP conectado y listo");
    }
    else if (strcmp(cliente->tipo, "MEMORY_STICK") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## Memory Stick de %d bytes conectada y lista", cliente->tamanio);
    }
    
 
    
    free(cliente->tipo);
    free(cliente);
    return NULL;
}

void aceptar_conexiones(int socket_servidor) {
    struct sockaddr_in dir_cliente;
    socklen_t tam_direccion = sizeof(struct sockaddr_in);
    
    while (1) {
        int socket_cliente = accept(socket_servidor, (struct sockaddr*)&dir_cliente, &tam_direccion);
        
        if (socket_cliente < 0) {
            log_error(logger, "Error al aceptar conexión");
            continue;
        }
      
        log_info(logger, "## Nueva conexion entrante (socket %d)", socket_cliente);

     
        int tipo;
        recv(socket_cliente, &tipo, sizeof(int), 0);
        
        t_cliente* nuevo_cliente = malloc(sizeof(t_cliente));
        nuevo_cliente->socket = socket_cliente;
        nuevo_cliente->tipo = malloc(50);
        
        switch(tipo) {
            case CPU:
                strcpy(nuevo_cliente->tipo, "CPU");
                recv(socket_cliente, &nuevo_cliente->id, sizeof(int), 0);
                break;
            case KS:
                strcpy(nuevo_cliente->tipo, "KERNEL");
                nuevo_cliente->id = -1;
                break;
            case SWAP:
                strcpy(nuevo_cliente->tipo, "SWAP");
                break;
            case MEMSTICK:
                strcpy(nuevo_cliente->tipo, "MEMORY_STICK");
                recv(socket_cliente, &nuevo_cliente->tamanio, sizeof(int), 0);
                break;
         
            default:
                log_error(logger, "## Identificacion fallida: tipo desconocido (%d) en socket %d", tipo, socket_cliente);
                free(nuevo_cliente->tipo);
                free(nuevo_cliente);
                close(socket_cliente);
                continue;
        }
     
        log_info(logger, "## Identificacion correcta: modulo %s en socket %d", nuevo_cliente->tipo, socket_cliente);

        pthread_t hilo;
        pthread_create(&hilo, NULL, manejar_cliente, (void*)nuevo_cliente);
        pthread_detach(hilo);
    }
}


int main(int argc, char* argv[]) {
    saludar("kernel_memory");
    obtener_config();
    
    logger = log_create("kernel_memory.log", "KERNEL_MEMORY", true, log_level);
    if (!logger) {
        printf("Error al crear el logger\n");
        return 1;
    }
    
    int socket_servidor = iniciar_servidor_kernel(puerto_escucha);
    if (socket_servidor < 0) {
        log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
        return 1;
    }
    
    log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
    aceptar_conexiones(socket_servidor);
    
    return 0;
}

void obtener_config() {
    config = config_create("kernel_memory.config");
    if (!config) {
        printf("Error al cargar la configuración\n");
        exit(1);
    }
    puerto_escucha = config_get_string_value(config, "PUERTO_ESCUCHA");
    log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}