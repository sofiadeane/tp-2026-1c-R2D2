#include <utils/hello.h>
#include "memory_stick.h"
#include <readline/readline.h>

t_log* logger;

int main(void){
    /* ----------------------MEMORY STICK COMO CLIENTE DEL MEMORY KERNEL---------------------------*/
    // datos del memory kernel
	int conexion_memKernel;
	char* ip_memKernel;
	char* puerto_memKernel;

	// Inicio LOGS & CONFIG
	logger = iniciar_logger();
	log_info(logger, "Logger Memory Sticks creado");

	t_config* config = iniciar_config();

	// Definimos el memory stick como memory stick y buscamos el tamanio en cofig
	int tipo = MEMSTICK;
	int tamanio = config_get_int_value(config, "TAMANIO");


    // Buscamos y loggeamos los valores de config
	ip_memKernel = config_get_string_value(config, "IP_KMEM");
	puerto_memKernel = config_get_string_value(config, "PUERTO_KMEM");

	//log_info(logger, "IP: %s", ip_memKernel);
	//log_info(logger, "Puerto: %s", puerto_memKernel);
	//log_info(logger, "Clave: %s", clave);
	//leer_consola(logger);


    //crear conexion
	conexion_memKernel = crear_conexion(ip_memKernel, puerto_memKernel);
	if (conexion_memKernel == -1) {
		log_error(logger, "No se pudo conectar al Kernel Memory en %s:%s", ip_memKernel, puerto_memKernel);
		return EXIT_FAILURE;
	}

	// Identificarse ante kernel_memory: MEMSTICK + tamanio
	
	send(conexion_memKernel, &tipo, sizeof(int), 0);
	send(conexion_memKernel, &tamanio, sizeof(int), 0);

	// Esperar confirmacion del kernel_memory
	int ok;
	recv(conexion_memKernel, &ok, sizeof(int), 0);
	log_info(logger, "Identificacion ante Kernel Memory exitosa");



    /* ---------------------- MEMORY STICK COMO SERVIDOR DEL CPU ---------------------------*/
	char* puerto_ms = config_get_string_value(config, "PUERTO");
	int servidor_memStick_fd = iniciar_servidor_kernel(puerto_ms);
	log_info(logger, "Memory Stick listo para recibir a la CPU en puerto %s", puerto_ms);
	int cpu_fd = esperar_cliente(servidor_memStick_fd);

	t_list* lista;
	while (1) {
		int cod_op = recibir_operacion(cpu_fd);
		switch (cod_op) {
		case MENSAJE:
			recibir_mensaje(cpu_fd);
			break;
		case PAQUETE:
			lista = recibir_paquete(cpu_fd);
			log_info(logger, "Me llegaron los siguientes valores:");
			list_iterate(lista, (void*) iterator);
			break;
		case -1:
			log_error(logger, "La CPU se desconecto. Apagando Memory Stick");
			terminar_programa(conexion_memKernel, logger, config);
			return EXIT_FAILURE;
		default:
			log_warning(logger, "Operacion desconocida");
			break;
		}
	}
	terminar_programa(conexion_memKernel, logger, config);
	return EXIT_SUCCESS;
}

// FUNCIONES MEM STICK COMO CLIENTE
t_log* iniciar_logger(void){
	t_log* nuevo_logger = log_create("plug&pray.log", "MEM_STICKS", true, LOG_LEVEL_INFO);

	if(nuevo_logger == NULL){
		printf("No se pudo crear el logger Memory Sticks\n");
		exit(EXIT_FAILURE);
	}
	
	return nuevo_logger;
}

t_config* iniciar_config(void){
	t_config* nuevo_config = config_create("memory_stick.config");
	if(nuevo_config == NULL){
		printf("No se pudo abrir memory_stick.config\n");
		abort();
	}

	return nuevo_config;
}

void leer_consola(t_log* logger){
	char* leido = readline("> ");

	while(leido != NULL && strcmp(leido, "") != 0) {
		log_info(logger, "%s", leido);
		free(leido);
		leido = readline("> ");
	}

	if(leido != NULL) {
		free(leido);
	}
}

void paquete(int conexion){
	char* leido;
	t_paquete* paquete = crear_paquete();

	leido = readline("> ");

	while(leido != NULL && strcmp(leido, "") != 0) {
		agregar_a_paquete(paquete, leido, strlen(leido) + 1);
		free(leido);
		leido = readline("> ");
	}

	if(leido != NULL) {
		free(leido);
	}

	enviar_paquete(paquete, conexion);
	eliminar_paquete(paquete);
}

void terminar_programa(int conexion, t_log* logger, t_config* config)
{
	log_destroy(logger);
	config_destroy(config);
	liberar_conexion(conexion);
}

void iterator(char* value) {
	    log_info(logger,"%s", value);
    }
