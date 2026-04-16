#include "../utils/utils.h"
#include "../utils/hello.h"

// KERNEL SCHEDULER ES CLIENTE DE KERNEL MEMORY
// aca creo la conexion con kernel memory (server)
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

// MODO SERVER (PARA I/O, N CPUS)

// t_log* iniciar_logger(void)
// {
// 	t_log* nuevo_logger=log_create("cliente_log.log","CLIENTE_LOG",true,LOG_LEVEL_INFO);
	
// 	if (nuevo_logger == NULL){
// 		perror("No se pudo crear el log");
// 		exit(EXIT_FAILURE);
// 	}

// 	return nuevo_logger;
// }

// int iniciar_servidor(char* puerto)
// {
// 	int socket_servidor;

// 	struct addrinfo hints, *servinfo;

// 	memset(&hints, 0, sizeof(hints));
// 	hints.ai_family = AF_INET;
// 	hints.ai_socktype = SOCK_STREAM;
// 	hints.ai_flags = AI_PASSIVE;

// 	getaddrinfo(NULL, puerto, &hints, &servinfo);

// 	// Creamos el socket de escucha del servidor
// 	socket_servidor = socket(servinfo->ai_family,
// 						servinfo->ai_socktype,
// 						servinfo->ai_protocol);
// 	log_info(logger, "se creo el socket");
// 	// Asociamos el socket a un puerto
// 	bind(socket_servidor, servinfo->ai_addr, servinfo->ai_addrlen);
// 	log_info(logger, "se asocio el socket");
// 	// Escuchamos las conexiones entrantes
// 	listen(socket_servidor, SOMAXCONN);
// 	log_info(logger, "se inicio el servidor");
// 	freeaddrinfo(servinfo);
// 	log_trace(logger,"Listo para escuchar a mi cliente");

// 	return socket_servidor;
// }

int esperar_conexion(int socket_servidor)
{
	log_info(logger,"estoy esperando un cliente");
	// Aceptamos un nuevo cliente
	int socket_cliente = accept(socket_servidor,NULL,NULL);
	log_info(logger, "Se conecto un cliente!");

	return socket_cliente;
}

//int RecibirEntero(int socket_emisor);

//void EnviarEntero(int socket_receptor, int entero);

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
