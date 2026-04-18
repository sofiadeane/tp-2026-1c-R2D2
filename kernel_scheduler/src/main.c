#include <scheduler.h>

int socket_servidor;
char* puerto_escucha;
t_config* config;
int socket_io;
t_log* logger;
t_log_level log_level;
char* ip_kernel_memory;
char* puerto_kernel_memory;
int socket_kernel_memory;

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


int main(){
    obtener_config();

    logger = log_create("kernel.log", "KERNEL",true,log_level);
    socket_servidor = iniciar_servidor(puerto_escucha);
    printf("Intentando conectar a IP: %s, Puerto: %s\n", ip_kernel_memory, puerto_kernel_memory);
    socket_kernel_memory = crear_conexion(ip_kernel_memory, puerto_kernel_memory);
    
    verificar_conexion(socket_kernel_memory);

//    log_info(logger, "llegue hasta aca");
//    socket_io = esperar_conexion(socket_servidor);
//    log_info(logger, "Se conecto un i/o");

    aceptar_conexiones(socket_servidor);
    // liberar_conexion();
    return 0;
}

typedef struct {
    int socket;
    char* tipo;  // "CPU", "IO", "PROCESO", etc.
    int id;      // Para identificar CPUs o procesos
} t_cliente_scheduler;

void* manejar_cliente(void* args) {
    t_cliente_scheduler* cliente = (t_cliente_scheduler*)args;
    
    int ok = 1;
    
    if (strcmp(cliente->tipo, "CPU") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## CPU %d conectada y lista", cliente->id);
        
        
    } else if (strcmp(cliente->tipo, "IO") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## I/O conectado y listo (socket %d)", cliente->socket);
        
    } else if (strcmp(cliente->tipo, "PROCESO") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## Proceso conectado (socket %d)", cliente->socket);
        
    } else {
        log_error(logger, "Tipo de cliente desconocido: %s", cliente->tipo);
        close(cliente->socket);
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
        int bytes_recibidos = recv(socket_cliente, &tipo, sizeof(int), 0);
        
        if (bytes_recibidos <= 0) {
            log_error(logger, "Error al recibir identificación del cliente");
            close(socket_cliente);
            continue;
        }
        
        t_cliente_scheduler* nuevo_cliente = malloc(sizeof(t_cliente_scheduler));
        nuevo_cliente->socket = socket_cliente;
        nuevo_cliente->tipo = malloc(50);
        

        switch(tipo) {
            case 1:  // CPU (ejemplo)
                strcpy(nuevo_cliente->tipo, "CPU");
                recv(socket_cliente, &nuevo_cliente->id, sizeof(int), 0);
                break;
                
            case 5:  // I/O
                strcpy(nuevo_cliente->tipo, "IO");
                nuevo_cliente->id = -1;
                break;
                
            case 3:  // PROCESO
                strcpy(nuevo_cliente->tipo, "PROCESO");
                recv(socket_cliente, &nuevo_cliente->id, sizeof(int), 0);
                break;
                
            default:
                log_error(logger, "## Identificacion fallida: tipo desconocido (%d) en socket %d", tipo, socket_cliente);
                free(nuevo_cliente->tipo);
                free(nuevo_cliente);
                close(socket_cliente);
                continue;
        }
        
        log_info(logger, "## Identificacion correcta: modulo %s en socket %d", 
                 nuevo_cliente->tipo, socket_cliente);
        
        // Crear un hilo para atender a este cliente
        pthread_t hilo;
        pthread_create(&hilo, NULL, manejar_cliente, (void*)nuevo_cliente);
        pthread_detach(hilo);  // El hilo se limpia automáticamente al terminar
    }
}
