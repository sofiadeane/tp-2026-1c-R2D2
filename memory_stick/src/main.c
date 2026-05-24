#include <utils/hello.h>
#include "memory_stick.h"

t_log* logger;
t_config* config;
t_log_level log_level;
char* puerto_escucha;

int main(void){
	saludar("memory_stick");

	obtener_config();

	logger = iniciar_logger();
	log_info(logger, "Logger Memory Sticks creado");

	/* ----------------------MEMORY STICK COMO CLIENTE DEL MEMORY KERNEL---------------------------*/
	int conexion_memKernel;
	char* ip_memKernel;
	char* puerto_memKernel;

	int tipo = MEMSTICK;
	int tamanio = config_get_int_value(config, "TAMANIO");

	ip_memKernel = config_get_string_value(config, "IP_KMEM");
	puerto_memKernel = config_get_string_value(config, "PUERTO_KMEM");

	conexion_memKernel = crear_conexion(ip_memKernel, puerto_memKernel);
	if (conexion_memKernel == -1) {
		log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s", ip_memKernel, puerto_memKernel);
		return EXIT_FAILURE;
	}

	send(conexion_memKernel, &tipo, sizeof(int), 0);
	send(conexion_memKernel, &tamanio, sizeof(int), 0);

	int ok;
	recv(conexion_memKernel, &ok, sizeof(int), 0);
	log_info(logger, "Identificacion ante Kernel Memory exitosa");

	/* ---------------------- MEMORY STICK COMO SERVIDOR DEL CPU ---------------------------*/
	int socket_servidor;

	socket_servidor = iniciar_servidor(puerto_escucha);
	if (socket_servidor < 0) {
		log_error(logger, "No se pudo iniciar el servidor en puerto %s", puerto_escucha);
		return EXIT_FAILURE;
	}

	cpus_conectadas = list_create();
	sem_init(&sem_cpus_libres, 0, 0);

	log_info(logger, "Servidor escuchando en puerto %s", puerto_escucha);
	aceptar_conexiones(socket_servidor);

	terminar_programa(socket_servidor, logger, config);
	return EXIT_SUCCESS;
}

void obtener_config() {
	config = config_create("memory_stick.config");
	if (!config) {
		printf("Error al cargar la configuracion\n");
		exit(EXIT_FAILURE);
	}
	puerto_escucha = config_get_string_value(config, "PUERTO_ESCUCHA");
	log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}

t_log* iniciar_logger(void){
	t_log* nuevo_logger = log_create("memory_stick.log", "MEM_STICKS", true, log_level);
	if (nuevo_logger == NULL) {
		printf("No se pudo crear el logger Memory Sticks\n");
		exit(EXIT_FAILURE);
	}
	return nuevo_logger;
}

void terminar_programa(int conexion, t_log* logger, t_config* config){
	log_destroy(logger);
	config_destroy(config);
	liberar_conexion(conexion);
}

/*
void* manejar_cliente(void* args) {
	t_cliente* cliente = (t_cliente*)args;

	int ok = 1;

	if (strcmp(cliente->tipo, "CPU") == 0) {
		send(cliente->socket, &ok, sizeof(int), 0);
		log_info(logger, "## CPU %d conectada y lista", cliente->id);
	} else {
		log_info(logger, "Se trato de conectar alguien q na q ver");
		free(cliente->tipo);
		free(cliente);
		return (void*)1;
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
			log_error(logger, "Error al aceptar conexion");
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
			default:
				log_error(logger, "## Identificacion fallida: tipo incorrecto (%d) en socket %d", tipo, socket_cliente);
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
*/