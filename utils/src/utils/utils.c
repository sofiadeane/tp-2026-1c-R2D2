#include "../utils/utils.h"
#include "../utils/hello.h"
#include <errno.h>
#include <netinet/tcp.h>

int crear_conexion(char *ip, char* puerto)
{
	struct addrinfo hints;
	struct addrinfo *server_info;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	//hints.ai_flags = AI_PASSIVE;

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

	// Los mensajes son chicos y salen en varios send(): sin esto el sistema retiene el
	// segundo hasta que confirman el primero (unos 40 ms por instruccion)
	int activado = 1;
	setsockopt(socket_cliente, IPPROTO_TCP, TCP_NODELAY, &activado, sizeof(activado));

	return socket_cliente;
}

// ---------------- Envio y recepcion por socket ----------------

// send() puede mandar solo una parte y, si el otro lado se cayo, mata al proceso con
// SIGPIPE. Aca se insiste hasta mandar todo y la caida se informa devolviendo false.
bool enviar_todo(int socket, const void* datos, size_t tamanio)
{
	const char* posicion = datos;
	while (tamanio > 0) {
		ssize_t enviados = send(socket, posicion, tamanio, MSG_NOSIGNAL);
		if (enviados == -1 && errno == EINTR) continue;
		if (enviados <= 0) return false;
		posicion += enviados;
		tamanio  -= enviados;
	}
	return true;
}

// Devuelve true solo si llegaron los `tamanio` bytes completos.
bool recibir_todo(int socket, void* destino, size_t tamanio)
{
	char* posicion = destino;
	while (tamanio > 0) {
		ssize_t recibidos = recv(socket, posicion, tamanio, MSG_WAITALL);
		if (recibidos == -1 && errno == EINTR) continue;
		if (recibidos <= 0) return false;
		posicion += recibidos;
		tamanio  -= recibidos;
	}
	return true;
}

// Recibe un texto precedido por su largo. El largo lo elige el que manda, asi que se
// rechaza si no entra en `destino`; el resultado siempre queda terminado en '\0'.
bool recibir_cadena(int socket, char* destino, int capacidad)
{
	int largo;
	if (!recibir_todo(socket, &largo, sizeof(int))) return false;
	if (largo <= 0 || largo > capacidad) return false;
	if (!recibir_todo(socket, destino, largo)) return false;
	destino[largo - 1] = '\0';
	return true;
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

	enviar_todo(socket_cliente, a_enviar, bytes);

	free(a_enviar);
}

void eliminar_paquete(t_paquete* paquete)
{
	free(paquete->buffer->stream);
	free(paquete->buffer);
	free(paquete);
}

// No cierra el socket: lo cierra quien lo abrio. Si se cerrara aca y despues otra vez en
// el llamador, el segundo close() podria cerrar la conexion nueva de otro hilo.
int recibir_operacion(int socket_cliente)
{
	int cod_op;
	return recibir_todo(socket_cliente, &cod_op, sizeof(int)) ? cod_op : -1;
}

// Devuelve NULL si se corto la conexion o si el tamanio es invalido. El buffer tiene un
// '\0' de mas al final, para que tratarlo como texto nunca lea fuera de el.
void* recibir_buffer(int* size, int socket_cliente)
{
	if (!recibir_todo(socket_cliente, size, sizeof(int))) return NULL;
	if (*size < 0 || *size > MAX_BUFFER) return NULL;

	void* buffer = calloc(1, (size_t) *size + 1);
	if (buffer != NULL && !recibir_todo(socket_cliente, buffer, *size)) {
		free(buffer);
		return NULL;
	}
	return buffer;
}

static bool campo_valido(char tipo, const char* datos, int tamanio, int entero_anterior)
{
	switch (tipo) {
		case 'i': return tamanio == sizeof(int);
		case 's': return tamanio > 0 && datos[tamanio - 1] == '\0';
		case 'r': return tamanio == sizeof(t_registros_cpu);
		case 'b': return tamanio == entero_anterior;
		default:  return false;
	}
}

// Separa un paquete en sus campos, comprobando que sean los que se esperan:
//   'i' entero de 4 bytes, 's' texto, 'r' registros de la CPU,
//   'b' bytes cuya cantidad es el entero anterior, '*' ignorar el resto.
// Devuelve NULL si no cumple, asi nadie usa un campo que falta o que es mas corto.
t_list* leer_campos(const char* stream, int size, const char* formato)
{
	t_list* campos = list_create();
	int posicion = 0;
	int entero_anterior = -1;

	for (; *formato != '\0' && *formato != '*'; formato++) {
		int tamanio = -1;
		if (size - posicion >= (int) sizeof(int)) {
			memcpy(&tamanio, stream + posicion, sizeof(int));
			posicion += sizeof(int);
		}
		if (tamanio < 0 || tamanio > size - posicion ||
		    !campo_valido(*formato, stream + posicion, tamanio, entero_anterior)) {
			list_destroy_and_destroy_elements(campos, free);
			return NULL;
		}

		char* campo = calloc(1, (size_t) tamanio + 1);
		memcpy(campo, stream + posicion, tamanio);
		posicion += tamanio;
		list_add(campos, campo);
		if (*formato == 'i') memcpy(&entero_anterior, campo, sizeof(int));
	}

	if (*formato == '\0' && posicion != size) {
		list_destroy_and_destroy_elements(campos, free);
		return NULL;
	}
	return campos;
}

t_list* recibir_campos(int socket_cliente, const char* formato)
{
	int size;
	char* stream = recibir_buffer(&size, socket_cliente);
	if (stream == NULL) return NULL;

	t_list* campos = leer_campos(stream, size, formato);
	free(stream);
	return campos;
}

uint32_t minimo_entre(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}
