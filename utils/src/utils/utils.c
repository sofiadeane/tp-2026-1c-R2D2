#include "../utils/utils.h"
#include "../utils/hello.h"

t_list* cpus_conectadas = NULL;
sem_t sem_cpus_libres;
pthread_mutex_t mutex_cpus = PTHREAD_MUTEX_INITIALIZER;

t_list* procesos = NULL;
pthread_mutex_t mutex_procesos = PTHREAD_MUTEX_INITIALIZER;
char* scripts_basepath = NULL;
int instruction_delay = 0;

int crear_conexion(char *ip, char* puerto)
{
	struct addrinfo hints;
	struct addrinfo *server_info;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	//hints.ai_flags = AI_PASSIVE;

	getaddrinfo(ip, puerto, &hints, &server_info);

	if (getaddrinfo(ip, puerto, &hints, &server_info) != 0) {
			perror("Error en getaddrinfo del cliente");
			return -1;
		}

	// Ahora vamos a crear el socket.
	int socket_cliente = 0;
	socket_cliente= socket(server_info->ai_family,
						   server_info->ai_socktype,
						   server_info->ai_protocol);

	// Ahora que tenemos el socket, vamos a conectarlo
	//connect(socket_cliente,server_info->ai_addr,server_info->ai_addrlen);

	if (socket_cliente == -1) {
        perror("Error creando el socket del cliente");
        freeaddrinfo(server_info);
        return -1;
    }

    // Validamos que connect() no devuelva error (-1)
    if (connect(socket_cliente, server_info->ai_addr, server_info->ai_addrlen) == -1) {
        perror("Error al conectar con el servidor (Connection refused)");
        close(socket_cliente);
        freeaddrinfo(server_info);
        return -1;
    }

	freeaddrinfo(server_info);

	return socket_cliente;
}

void liberar_conexion(int socket_cliente)
{
	close(socket_cliente);
}

int esperar_conexion(int socket_servidor)
{
	log_info(logger,"estoy esperando un cliente");
	// Aceptamos un nuevo cliente
	int socket_cliente = accept(socket_servidor,NULL,NULL);
	
    if (socket_cliente == -1) {
		log_error(logger, "No se pudo aceptar la conexion del cliente");
		return -1;
	}

    log_info(logger, "Se conecto un cliente!");

	return socket_cliente;
}


void verificar_conexion(int socket_kernel_memory){
	    if (socket_kernel_memory != -1) {
        t_modulo mi_tipo = KS;
        
        if (send(socket_kernel_memory, &mi_tipo, sizeof(int), 0) == -1) {
            perror("Error al enviar la identificación al servidor");
            close(socket_kernel_memory);
        } else {
            printf("Identificación enviada. Esperando confirmación...\n");

            int confirmacion = 0;
            int bytes_recibidos = recv(socket_kernel_memory, &confirmacion, sizeof(int), 0);
            
            if (bytes_recibidos > 0 && confirmacion == 1) {
                printf("¡Handshake exitoso! Conectado a Kernel Memory correctamente.\n");
            } else {
                printf("Error en el handshake. El servidor no confirmó la conexión.\n");
                close(socket_kernel_memory);
            }
        }
    } else {
        printf("No se pudo establecer la conexión inicial a nivel red.\n");
    }
}


// Funciones para manejar mensajes

void* serializar_paquete(t_paquete* paquete, int bytes)
{
	void* magic = malloc(bytes);
	int desplazamiento = 0;

	memcpy(magic + desplazamiento, &(paquete->codigo_operacion), sizeof(int));
	desplazamiento += sizeof(int);
	memcpy(magic + desplazamiento, &(paquete->buffer->size), sizeof(int));
	desplazamiento += sizeof(int);
	memcpy(magic + desplazamiento, paquete->buffer->stream, paquete->buffer->size);

	return magic;
}

void enviar_mensaje(char* mensaje, int socket_cliente)
{
	t_paquete* paquete = malloc(sizeof(t_paquete));

	paquete->codigo_operacion = MENSAJE;
	paquete->buffer = malloc(sizeof(t_buffer));
	paquete->buffer->size = strlen(mensaje) + 1;
	paquete->buffer->stream = malloc(paquete->buffer->size);
	memcpy(paquete->buffer->stream, mensaje, paquete->buffer->size);

	int bytes = paquete->buffer->size + 2*sizeof(int);

	void* a_enviar = serializar_paquete(paquete, bytes);

	send(socket_cliente, a_enviar, bytes, 0);

	free(a_enviar);
	eliminar_paquete(paquete);
}

void crear_buffer(t_paquete* paquete)
{
	paquete->buffer = malloc(sizeof(t_buffer));
	paquete->buffer->size = 0;
	paquete->buffer->stream = NULL;
}

t_paquete* crear_paquete(void)
{
	t_paquete* paquete = malloc(sizeof(t_paquete));
	paquete->codigo_operacion = PAQUETE;
	crear_buffer(paquete);
	return paquete;
}

void agregar_a_paquete(t_paquete* paquete, void* valor, int tamanio)
{
	paquete->buffer->stream = realloc(paquete->buffer->stream, paquete->buffer->size + tamanio + sizeof(int));

	memcpy(paquete->buffer->stream + paquete->buffer->size, &tamanio, sizeof(int));
	memcpy(paquete->buffer->stream + paquete->buffer->size + sizeof(int), valor, tamanio);

	paquete->buffer->size += tamanio + sizeof(int);
}

void enviar_paquete(t_paquete* paquete, int socket_cliente)
{
	int bytes = paquete->buffer->size + 2*sizeof(int);
	void* a_enviar = serializar_paquete(paquete, bytes);

	send(socket_cliente, a_enviar, bytes, 0);

	free(a_enviar);
}

void eliminar_paquete(t_paquete* paquete)
{
	free(paquete->buffer->stream);
	free(paquete->buffer);
	free(paquete);
}

int recibir_operacion(int socket_cliente)
{
	int cod_op;
	if(recv(socket_cliente, &cod_op, sizeof(int), MSG_WAITALL) > 0)
		return cod_op;
	else
	{
		close(socket_cliente);
		return -1;
	}
}

void* recibir_buffer(int* size, int socket_cliente){
	void * buffer;

	recv(socket_cliente, size, sizeof(int), MSG_WAITALL);
	buffer = malloc(*size);
	recv(socket_cliente, buffer, *size, MSG_WAITALL);

	return buffer;
}

void recibir_mensaje(int socket_cliente){
	int size;
	char* buffer = recibir_buffer(&size, socket_cliente);
	log_info(logger, "Me llego el mensaje %s", buffer);
	free(buffer);
}

t_list* recibir_paquete(int socket_cliente){
	int size;
	int desplazamiento = 0;
	void * buffer;
	t_list* valores = list_create();
	int tamanio;

	buffer = recibir_buffer(&size, socket_cliente);
	while(desplazamiento < size)
	{
		memcpy(&tamanio, buffer + desplazamiento, sizeof(int));
		desplazamiento+=sizeof(int);
		char* valor = malloc(tamanio);
		memcpy(valor, buffer+desplazamiento, tamanio);
		desplazamiento+=tamanio;
		list_add(valores, valor);
	}
	free(buffer);
	return valores;
}
/*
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
*/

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
    else if (strcmp(cliente->tipo, "IO") == 0) {
        send(cliente->socket, &ok, sizeof(int), 0);
        log_info(logger, "## I/O conectado y listo (socket %d)", cliente->socket);
        
    } 

    atender_cliente(cliente->socket, cliente->tipo);
 
    close(cliente->socket);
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
                t_cpu* nueva_cpu = malloc(sizeof(t_cpu));

                nueva_cpu->id = nuevo_cliente->id;
                nueva_cpu->socket = socket_cliente;
                nueva_cpu->socket_interrupt = -1;
                nueva_cpu->libre = true;

                pthread_mutex_lock(&mutex_cpus);

                list_add(cpus_conectadas, nueva_cpu);

                pthread_mutex_unlock(&mutex_cpus);

                sem_post(&sem_cpus_libres);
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
			case IO:
                strcpy(nuevo_cliente->tipo, "IO");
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

void atender_cliente(int socket_cliente, char* tipo_cliente) {
    int cod_op;
    
    // Bucle infinito escuchando peticiones
    while ((cod_op = recibir_operacion(socket_cliente)) != -1) {
        
        switch (cod_op) {
            case INICIAR_PROCESO:
            log_info(logger, "Peticion de INICIAR_PROCESO recibida.");
            t_list* paquete_inicio = recibir_paquete(socket_cliente);
            
            uint32_t* pid_ptr = list_get(paquete_inicio, 0);
            uint32_t pid = *pid_ptr;
            char* path_completo = list_get(paquete_inicio, 1);
            char* nombre_archivo = strrchr(path_completo, '/');
            if (nombre_archivo != NULL) {
                nombre_archivo++;
            } else {
                nombre_archivo = path_completo;
            }

            log_info(logger, "Me pidieron crear estructuras para el PID %d con path %s", pid, path_completo);
            
            t_proceso_km* nuevo_proceso = malloc(sizeof(t_proceso_km));
            nuevo_proceso->pid = pid;
            nuevo_proceso->path = strdup(nombre_archivo);
            nuevo_proceso->contexto = (t_registros_cpu){0}; // Inicializar contexto en 0
    
            pthread_mutex_lock(&mutex_procesos);
            list_add(procesos, nuevo_proceso);
            pthread_mutex_unlock(&mutex_procesos);
    
            log_info(logger, "## PID: %d - Proceso Creado", pid);

            list_destroy_and_destroy_elements(paquete_inicio, free);
            break;
            case PEDIR_INSTRUCCIONES: {
                t_list* paquete_inst = recibir_paquete(socket_cliente);
                uint32_t pid = *(uint32_t*) list_get(paquete_inst, 0);
                uint32_t program_counter = *(uint32_t*) list_get(paquete_inst, 1);
                list_destroy_and_destroy_elements(paquete_inst, free);
                
                // Buscar el proceso en la lista
                pthread_mutex_lock(&mutex_procesos);
                t_proceso_km* proceso = NULL;
                for (int i = 0; i < list_size(procesos); i++) {
                    t_proceso_km* p = list_get(procesos, i);
                    if (p->pid == pid) {
                        proceso = p;
                        break;
                    }
                }
                pthread_mutex_unlock(&mutex_procesos);
                
                char* instruccion = NULL;
                
                if (proceso == NULL) {
                    log_error(logger, "PID %d no encontrado para obtener instrucción", pid);
                    instruccion = strdup("EXIT");
                } else {
                    // Construir la ruta completa
                    char path_completo[512];
                    snprintf(path_completo, sizeof(path_completo), "%s/%s", scripts_basepath, proceso->path);
                    
                    // Leer el archivo
                    FILE* archivo = fopen(path_completo, "r");
                    if (archivo == NULL) {
                        log_error(logger, "No se pudo abrir el archivo: %s", path_completo);
                        instruccion = strdup("EXIT");
                    } else {
                        // Saltar líneas hasta llegar al program_counter
                        char* linea = NULL;
                        size_t len = 0;
                        ssize_t read;
                        int linea_actual = 0;
                        instruccion = NULL;
                        
                        while ((read = getline(&linea, &len, archivo)) != -1) {
                            if (linea_actual == program_counter) {
                                // Eliminar salto de línea
                                if (linea[read - 1] == '\n') {
                                    linea[read - 1] = '\0';
                                }
                                instruccion = strdup(linea);
                                break;
                            }
                            linea_actual++;
                        }
                        free(linea);
                        fclose(archivo);
                        
                        if (instruccion == NULL) {
                            log_error(logger, "No se encontró instrucción en línea %d para PID %d", program_counter, pid);
                            instruccion = strdup("EXIT");
                        }
                    }
                }
                
                // Simular delay
                usleep(instruction_delay * 1000);
                
                // Enviar la instrucción
                log_info(logger, "## PID: %d - Obtener instrucción: %d - Instrucción: %s", pid, program_counter, instruccion);
                
                op_code resp = PEDIR_INSTRUCCIONES;
                send(socket_cliente, &resp, sizeof(op_code), 0);
                int inst_size = strlen(instruccion) + 1;
                send(socket_cliente, &inst_size, sizeof(int), 0);
                send(socket_cliente, instruccion, inst_size, 0);
                
                free(instruccion);
                break;
            }
            case PEDIR_CONTEXTO: {
                t_list* paquete_ctx = recibir_paquete(socket_cliente);
                list_destroy_and_destroy_elements(paquete_ctx, free);
                t_registros_cpu ctx_mock = {0};
                int ctx_size = sizeof(t_registros_cpu);
                send(socket_cliente, &ctx_size, sizeof(int), 0);
                send(socket_cliente, &ctx_mock, ctx_size, 0);
                log_info(logger, "PEDIR_CONTEXTO: devolviendo contexto en cero (mock)");
                break;
            }
            case GUARDAR_CONTEXTO: {
                t_list* paquete_gctx = recibir_paquete(socket_cliente);
                list_destroy_and_destroy_elements(paquete_gctx, free);
                log_info(logger, "GUARDAR_CONTEXTO: recibido y descartado (mock)");
                break;
            }
            case CONSULTAR_ESPACIO_LIBRE:
                log_info(logger, "Me consultaron espacio libre. Devolviendo 4096...");
                int espacio_mock = 4096;
                send(socket_cliente, &espacio_mock, sizeof(int), 0);
                break;

            case LEER_MEMORIA:
            case ESCRIBIR_MEMORIA:
                log_info(logger, "Petición de lectura/escritura recibida. Respondiendo OK...");
                int ok = 1;
                send(socket_cliente, &ok, sizeof(int), 0);
                break;

            case MENSAJE:
                recibir_mensaje(socket_cliente);
                break;

            default:
                log_warning(logger, "Operación desconocida o no implementada: %d", cod_op);
                break;
        }
    }
    
    log_warning(logger, "El cliente %s se desconectó.", tipo_cliente);
}

t_cpu* registrar_cpu(int socket, int cpu_id) {
    t_cpu* nueva_cpu = malloc(sizeof(t_cpu));
    nueva_cpu->id = cpu_id;
    nueva_cpu->socket = socket;
    nueva_cpu->socket_interrupt = -1;
    nueva_cpu->libre = true;

    pthread_mutex_lock(&mutex_cpus);
    list_add(cpus_conectadas, nueva_cpu);
    pthread_mutex_unlock(&mutex_cpus);

    sem_post(&sem_cpus_libres);

    return nueva_cpu;
}