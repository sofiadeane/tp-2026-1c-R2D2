#include "utils/hello.h"
#include <netinet/tcp.h>

void saludar(char* quien) {
    printf("Hola desde %s!!\n", quien);
}

int iniciar_servidor(char* puerto) {
    int socket_servidor;
    struct addrinfo hints, *servinfo;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(NULL, puerto, &hints, &servinfo) != 0) {
        perror("Error en getaddrinfo");
        return -1;
    }

    socket_servidor = socket(servinfo->ai_family, 
                             servinfo->ai_socktype,
                             servinfo->ai_protocol);

    if (socket_servidor < 0) {
        perror("Error al crear socket");
        freeaddrinfo(servinfo);
        return -1;
    }

    int activado = 1;
    setsockopt(socket_servidor, SOL_SOCKET, SO_REUSEADDR, &activado, sizeof(activado));
    // Lo heredan las conexiones aceptadas (ver crear_conexion)
    setsockopt(socket_servidor, IPPROTO_TCP, TCP_NODELAY, &activado, sizeof(activado));

    if (bind(socket_servidor, servinfo->ai_addr, servinfo->ai_addrlen) != 0) {
        perror("Error en bind");
        close(socket_servidor);
        freeaddrinfo(servinfo);
        return -1;
    }

    if (listen(socket_servidor, SOMAXCONN) != 0) {
        perror("Error en listen");
        close(socket_servidor);
        freeaddrinfo(servinfo);
        return -1;
    }

    freeaddrinfo(servinfo);
    return socket_servidor;
}
