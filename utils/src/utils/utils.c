#include "../utils/utils.h"

// KERNEL SCHEDULER ES CLIENTE DE KERNEL MEMORY
// aca creo la conexion con kernel memory (server)
int crear_conexion(char *ip, char* puerto)
{
	struct addrinfo hints;
	struct addrinfo *server_info;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_PASSIVE;

	getaddrinfo(ip, puerto, &hints, &server_info);

	// Ahora vamos a crear el socket.
	int socket_cliente = 0;
	socket_cliente= socket(server_info->ai_family,
						   server_info->ai_socktype,
						   server_info->ai_protocol);

	// Ahora que tenemos el socket, vamos a conectarlo
	connect(socket_cliente,server_info->ai_addr,server_info->ai_addrlen);

	freeaddrinfo(server_info);

	return socket_cliente;
}

void liberar_conexion(int socket_cliente)
{
	close(socket_cliente);
}

// MODO SERVER (PARA I/O, N CPUS)

t_log* iniciar_logger(void)
{
	t_log* nuevo_logger=log_create("cliente_log.log","CLIENTE_LOG",true,LOG_LEVEL_INFO);
	
	if (nuevo_logger == NULL){
		perror("No se pudo crear el log");
		exit(EXIT_FAILURE);
	}

	return nuevo_logger;
}

int iniciar_servidor(char* puerto)
{
	int socket_servidor;

	struct addrinfo hints, *servinfo;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_PASSIVE;

	getaddrinfo(NULL, puerto, &hints, &servinfo);

	// Creamos el socket de escucha del servidor
	socket_servidor = socket(servinfo->ai_family,
						servinfo->ai_socktype,
						servinfo->ai_protocol);

	// Asociamos el socket a un puerto
	bind(socket_servidor, servinfo->ai_addr, servinfo->ai_addrlen);

	// Escuchamos las conexiones entrantes
	listen(socket_servidor, SOMAXCONN);

	freeaddrinfo(servinfo);
	log_trace(logger,"Listo para escuchar a mi cliente");

	return socket_servidor;
}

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

